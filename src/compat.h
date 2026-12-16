#pragma once
/*
 * Shared helpers for sddm-gnome-compat: daemon <-> worker framing and
 * process-identity helpers. The framing protocol is private to this
 * binary (socketpair between daemon and its forked PAM workers).
 */
#include <glib.h>
#include <glib-unix.h>
#include <gio/gio.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

/* Worker -> daemon frame types */
#define FRAME_READY        'R' /* payload empty */
#define FRAME_PROMPT_OFF   'P' /* payload: prompt text */
#define FRAME_PROMPT_ON    'p' /* payload: prompt text */
#define FRAME_TEXT_INFO    'i' /* payload: info text */
#define FRAME_ERROR_MSG    'e' /* payload: error text */
#define FRAME_RESULT_OK    'K' /* payload empty */
#define FRAME_RESULT_FAIL  'F' /* payload empty */
#define FRAME_RESULT_UNAVAIL 'U' /* payload: message */
#define FRAME_CLOSE        'X' /* payload empty (worker exiting) */

/* Daemon -> worker frame types */
#define FRAME_ANSWER       'A' /* payload: answer bytes (no NUL) */
#define FRAME_ACK          'k' /* payload empty */
#define FRAME_CANCEL       'C' /* payload empty */

#define WORKER_FD 3
#define FRAME_TIMEOUT_MS 180000

static inline int
write_all (int fd, const void *buf, gsize len)
{
    const char *p = buf;
    while (len > 0) {
        ssize_t n = write (fd, p, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        p += n;
        len -= (gsize) n;
    }
    return 0;
}

static inline int
read_all_poll (int fd, void *buf, gsize len, int timeout_ms)
{
    char *p = buf;
    while (len > 0) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll (&pfd, 1, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (pr == 0)
            return -2; /* timeout */
        if (pfd.revents & (POLLHUP | POLLERR))
            return -1;
        ssize_t n = read (fd, p, len);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            return -1;
        p += n;
        len -= (gsize) n;
    }
    return 0;
}

/* Send one frame: [uint32 type][uint32 len][payload]. Native endian:
 * the socketpair never leaves this machine/process family. */
static inline int
frame_write (int fd, char type, const char *payload, gsize len)
{
    guint32 hdr[2] = { (guint32) (unsigned char) type, (guint32) len };
    if (write_all (fd, hdr, sizeof hdr) < 0)
        return -1;
    if (len > 0 && write_all (fd, payload, len) < 0)
        return -1;
    return 0;
}

/* Read one frame. On success returns 0 and sets *out_buf (malloc'd,
 * always NUL-terminated for convenience; may contain no NULs in the
 * payload itself for answers). Returns -1 on EOF/error, -2 timeout. */
static inline int
frame_read (int fd, char *type_out, char **out_buf, gsize *out_len,
            int timeout_ms)
{
    guint32 hdr[2];
    int rc = read_all_poll (fd, hdr, sizeof hdr, timeout_ms);
    if (rc != 0)
        return rc;
    gsize len = hdr[1];
    /* Sanity cap: PAM prompts/answers are small; 1 MiB is generous. */
    if (len > 1024 * 1024)
        return -1;
    char *buf = g_malloc (len + 1);
    rc = read_all_poll (fd, buf, len, timeout_ms);
    if (rc != 0) {
        g_free (buf);
        return rc;
    }
    buf[len] = '\0';
    *type_out = (char) (unsigned char) hdr[0];
    *out_buf = buf;
    *out_len = len;
    return 0;
}

static inline void
wipe_free (void *p, gsize len)
{
    if (p != NULL) {
        explicit_bzero (p, len);
        g_free (p);
    }
}

/* pidfd helpers (Linux 5.3+). Returns fd or -1. */
static inline int
compat_pidfd_open (pid_t pid)
{
#ifndef SYS_pidfd_open
#  define SYS_pidfd_open 434
#endif
    return (int) syscall (SYS_pidfd_open, pid, 0);
}

/* Returns TRUE if process referred to by pidfd has exited. */
static inline gboolean
compat_pidfd_exited (int pidfd)
{
    struct pollfd pfd = { .fd = pidfd, .events = POLLIN };
    int pr;
    do {
        pr = poll (&pfd, 1, 0);
    } while (pr < 0 && errno == EINTR);
    return pr > 0 && (pfd.revents & POLLIN);
}

/* Start time (field 22 of /proc/<pid>/stat), 0 on error. Distinguishes
 * pid reuse: same pid, different starttime => different process. */
static inline guint64
compat_proc_starttime (pid_t pid)
{
    char path[64];
    snprintf (path, sizeof path, "/proc/%d/stat", (int) pid);
    char *content = NULL;
    if (!g_file_get_contents (path, &content, NULL, NULL))
        return 0;
    /* comm is in parens and may contain spaces: parse after last ')'. */
    char *rp = strrchr (content, ')');
    if (rp == NULL) {
        g_free (content);
        return 0;
    }
    /* Tokens after ')' start at field 3 (state). starttime is field 22,
     * i.e. token index 22-3 = 19. */
    char *save = NULL;
    char *tok = strtok_r (rp + 1, " ", &save);
    guint64 val = 0;
    for (int idx = 0; tok != NULL && idx < 19; idx++)
        tok = strtok_r (NULL, " ", &save);
    if (tok != NULL)
        val = g_ascii_strtoull (tok, NULL, 10);
    g_free (content);
    return val;
}
