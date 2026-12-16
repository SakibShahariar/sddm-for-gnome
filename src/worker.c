/*
 * PAM worker for sddm-gnome-compat.
 *
 * One short-lived child process per authentication conversation,
 * fork+exec'd by the daemon with a socketpair on fd 3. It performs a
 * single PAM reauthentication transaction (never a login session) and
 * relays conversation prompts to the daemon over that socketpair.
 *
 *   sddm-gnome-compat --worker <wire-service> <pam-service> <username> <tty|->
 *
 * Worker -> daemon frames are defined in compat.h. The worker never
 * talks to GNOME Shell, logind, or the system bus directly, and never
 * logs prompt answers.
 */
#define _GNU_SOURCE
#include "compat.h"

#include <security/pam_appl.h>
#include <stdlib.h>

static int worker_fd = WORKER_FD;

static int
send_frame (char type, const char *payload)
{
    return frame_write (worker_fd, type, payload, payload ? strlen (payload) : 0);
}

/* Read one daemon frame with the standard timeout. */
static int
recv_frame (char *type, char **buf, gsize *len)
{
    return frame_read (worker_fd, type, buf, len, FRAME_TIMEOUT_MS);
}

/* PAM conversation function: relay each prompt to the daemon and wait
 * for the answer. All local copies of answers are wiped after use. */
static int
worker_conv (int num_msg, const struct pam_message **msg,
             struct pam_response **resp, void *appdata_ptr)
{
    (void) appdata_ptr;
    if (num_msg <= 0 || num_msg > PAM_MAX_NUM_MSG)
        return PAM_CONV_ERR;

    struct pam_response *responses =
        g_new0 (struct pam_response, num_msg);

    for (int i = 0; i < num_msg; i++) {
        const struct pam_message *m = msg[i];
        responses[i].resp_retcode = 0;
        responses[i].resp = NULL;

        bool is_prompt = (m->msg_style == PAM_PROMPT_ECHO_OFF ||
                          m->msg_style == PAM_PROMPT_ECHO_ON);
        bool is_info = (m->msg_style == PAM_TEXT_INFO);
        bool is_error = (m->msg_style == PAM_ERROR_MSG);

        if (!is_prompt && !is_info && !is_error)
            goto fail;

        char ftype = is_prompt
            ? (m->msg_style == PAM_PROMPT_ECHO_OFF ? FRAME_PROMPT_OFF
                                                   : FRAME_PROMPT_ON)
            : (is_info ? FRAME_TEXT_INFO : FRAME_ERROR_MSG);
        const char *text = m->msg ? m->msg : "";

        if (send_frame (ftype, text) < 0)
            goto fail;

        char rtype = 0;
        char *rbuf = NULL;
        gsize rlen = 0;
        if (recv_frame (&rtype, &rbuf, &rlen) != 0) {
            wipe_free (rbuf, rlen);
            goto fail;
        }

        if (is_prompt) {
            if (rtype != FRAME_ANSWER) {
                wipe_free (rbuf, rlen);
                goto fail;
            }
            /* Hand ownership to libpam (it frees responses). */
            char *copy = g_malloc (rlen + 1);
            memcpy (copy, rbuf, rlen);
            copy[rlen] = '\0';
            responses[i].resp = copy;
            wipe_free (rbuf, rlen);
        } else {
            if (rtype != FRAME_ACK) {
                wipe_free (rbuf, rlen);
                goto fail;
            }
            wipe_free (rbuf, rlen);
        }
    }

    *resp = responses;
    return PAM_SUCCESS;

fail:
    for (int i = 0; i < num_msg; i++) {
        if (responses[i].resp != NULL) {
            explicit_bzero (responses[i].resp, strlen (responses[i].resp));
            free (responses[i].resp);
            responses[i].resp = NULL;
        }
    }
    g_free (responses);
    return PAM_CONV_ERR;
}

#ifdef COMPAT_TESTING
/*
 * Host-test mode: only compiled with TESTING=1, and refuses to run as
 * root (the production daemon always runs as root, so this path can
 * never be taken in production). Env COMPAT_TEST_PAM_MODE:
 *   permit      - prompt once, accept any answer
 *   deny        - prompt once, always fail
 *   unavailable - report the PAM service unavailable immediately
 * Real PAM behaviour is tested in the VM (see tests/). This exists so
 * the D-Bus protocol can be tested on a developer host without
 * touching /etc/pam.d (Fedora libpam ignores PAM_CONF_DIR).
 */
static int
worker_main_test (const char *mode)
{
    if (geteuid () == 0) {
        g_printerr ("compat-test: refusing test mode as root\n");
        return 2;
    }
    if (g_strcmp0 (mode, "unavailable") == 0) {
        send_frame (FRAME_RESULT_UNAVAIL, "test service unavailable");
        return 1;
    }
    if (send_frame (FRAME_READY, NULL) < 0)
        return 1;
    if (send_frame (FRAME_PROMPT_OFF, "Password: ") < 0)
        return 1;
    char rtype = 0;
    char *rbuf = NULL;
    gsize rlen = 0;
    if (recv_frame (&rtype, &rbuf, &rlen) != 0 || rtype != FRAME_ANSWER) {
        wipe_free (rbuf, rlen);
        return 1;
    }
    wipe_free (rbuf, rlen);
    if (g_strcmp0 (mode, "permit") == 0) {
        send_frame (FRAME_RESULT_OK, NULL);
        return 0;
    }
    send_frame (FRAME_RESULT_FAIL, NULL);
    return 1;
}
#endif

int
worker_main (int argc, char **argv)
{
    /* argv: --worker <wire-service> <pam-service> <username> <tty|-> */
    if (argc < 6) {
        g_printerr ("worker: bad arguments\n");
        return 2;
    }
    const char *wire_service = argv[2];
    const char *pam_service = argv[3];
    const char *username = argv[4];
    const char *tty = argv[5];

#ifdef COMPAT_TESTING
    const char *test_mode = g_getenv ("COMPAT_TEST_PAM_MODE");
    if (test_mode != NULL && geteuid () != 0)
        return worker_main_test (test_mode);
#endif

    struct pam_conv conv = { .conv = worker_conv, .appdata_ptr = NULL };
    pam_handle_t *pamh = NULL;

    int rc = pam_start (pam_service, username, &conv, &pamh);
    if (rc != PAM_SUCCESS) {
        char ftype = (rc == PAM_MODULE_UNKNOWN || rc == PAM_SERVICE_ERR)
            ? FRAME_RESULT_UNAVAIL : FRAME_RESULT_FAIL;
        send_frame (ftype, "pam_start failed");
        if (pamh != NULL)
            pam_end (pamh, rc);
        return 1;
    }

    if (tty != NULL && tty[0] != '\0' && g_strcmp0 (tty, "-") != 0)
        pam_set_item (pamh, PAM_TTY, tty);

    if (send_frame (FRAME_READY, NULL) < 0) {
        pam_end (pamh, PAM_CONV_ERR);
        return 1;
    }

    gboolean password_required =
        (g_strcmp0 (wire_service, "gdm-password") == 0);
    int auth_flags = password_required ? PAM_DISALLOW_NULL_AUTHTOK : 0;

    rc = pam_authenticate (pamh, auth_flags);
    if (rc != PAM_SUCCESS) {
        char ftype = FRAME_RESULT_FAIL;
#ifdef PAM_AUTHINFO_UNAVAIL
        if (rc == PAM_AUTHINFO_UNAVAIL)
            ftype = FRAME_RESULT_UNAVAIL;
#endif
#ifdef PAM_MODULE_UNKNOWN
        if (rc == PAM_MODULE_UNKNOWN)
            ftype = FRAME_RESULT_UNAVAIL;
#endif
        send_frame (ftype, "authentication failed");
        pam_end (pamh, rc);
        return 1;
    }

    /* Account check, with GDM's reauthentication semantics (verified
     * against gdm-session-worker.c in RESEARCH.md §11/§22): a forced
     * password change is attempted when required, then the result is
     * overridden to success for reauthentication. */
    rc = pam_acct_mgmt (pamh, auth_flags);
    if (rc == PAM_NEW_AUTHTOK_REQD) {
        int rc_ch = pam_chauthtok (pamh, PAM_CHANGE_EXPIRED_AUTHTOK);
        (void) rc_ch; /* reauth override below, mirroring GDM */
    }
    /* Reauthentication override: the user already proved identity at
     * login; acct/chauthtok outcomes must not lock them out here. */
    rc = PAM_SUCCESS;

    /* Refresh credentials (krb5 etc.) without establishing a session.
     * Mirrors GDM's accredit step for reauth (PAM_REINITIALIZE_CRED),
     * with the same success override on failure. */
    int rc_cred = pam_setcred (pamh, PAM_REINITIALIZE_CRED);
    (void) rc_cred;

    if (send_frame (FRAME_RESULT_OK, NULL) < 0) {
        pam_end (pamh, PAM_CONV_ERR);
        return 1;
    }

    pam_end (pamh, PAM_SUCCESS);
    return 0;
}
