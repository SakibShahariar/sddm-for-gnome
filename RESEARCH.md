# SDDM/GNOME Compatibility — Upstream Architecture Audit

**Date:** 2026-12-16
**Scope:** Research only. No source code was modified, no display manager, PAM,
SELinux or systemd configuration was changed for this audit, and no
authentication or session-switching experiments were performed during it.
Passive runtime observation on the already-rebooted test host (journal,
`busctl` name-owner queries, file timestamps) is cited where used and marked
**[VERIFIED host]**; everything else is source inspection, marked
**[VERIFIED source]**, or explicitly labelled **[HYPOTHESIS]** /
**[UNRESOLVED]**.

## 1. Executive summary

- `Super+L` does nothing under SDDM because GNOME Shell **deliberately refuses
  to create its lock screen** unless it can talk to a daemon owning the
  `org.gnome.DisplayManager` D-Bus name. Stock SDDM owns only
  `org.freedesktop.DisplayManager`. This is a hard gate in a few lines of
  Shell JS, not a session-launch failure: GNOME starts, logind sessions are
  created, keyring unlock works — only the shield is never instantiated.
- Unlocking is equally GDM-coupled by design: Shell's unlock dialog obtains a
  `Gdm.UserVerifier` from GDM (via a per-request private D-Bus "reauthentication
  channel") and brokers the PAM conversation over D-Bus.
  **[VERIFIED source]**
- **SDDM can support GNOME locking without running GDM.** The missing piece is
  exactly one well-defined protocol surface: `org.gnome.DisplayManager.Manager`
  (`Version`, `RegisterSession`, `RegisterDisplay`,
  `OpenReauthenticationChannel`) plus a `UserVerifier` PAM broker behind the
  reauthentication channel. Everything below that — session creation via
  `pam_systemd`, logind registration, VT management, lock/unlock signalling via
  logind — already works under SDDM today.
- **Recommended strategy:** a small separate compatibility daemon
  (working name `sddm-gnome-compat`) implementing that surface in C/GLib,
  shipped as a Fedora integration package, leaving SDDM and GNOME Shell
  unmodified. It can later be upstreamed into an SDDM fork if proven. Patching
  GNOME Shell is rejected (unprivileged Shell cannot do PAM itself; a fork
  would chase every Shell release).
- Estimated effort for a password-only MVP: **~4–8 developer-days** including
  tests on Fedora; fingerprint/smartcard parity adds several days. The risky
  parts are not code volume but protocol fidelity (libgdm client expectations),
  sender authentication, and SELinux packaging. See §10.

## 2. Root-cause analysis of the `Super + L` failure

### 2.1 Complete execution path (traced in source)

1. **Keybinding definition [VERIFIED source]**
   `gnome-settings-daemon/data/org.gnome.settings-daemon.plugins.media-keys.gschema.xml.in`
   defines key `screensaver` with default `['<Super>l']` (lines 64–68, 222–226).
   The media-keys plugin maps the `"screensaver"` action name in its key table
   (`plugins/media-keys/gsd-media-keys-manager.c:3057`).

2. **Shortcut handling — gnome-settings-daemon, not GNOME Shell [VERIFIED source]**
   `gsd-media-keys-manager.c:2490–2492`: `case SCREENSAVER_KEY: do_lock_screensaver(manager)`.
   `do_lock_screensaver()` (lines 1369–1381) lazily obtains a synchronous
   proxy for `org.gnome.ScreenSaver` and calls `Lock()` on it
   (`gsd_screen_saver_call_lock`, generated from
   `gnome-settings-daemon/org.gnome.ScreenSaver.xml`). On failure it only logs
   `Couldn't lock screen: …` (`on_screen_locked`, lines 1353–1367). gsd never
   checks anything about the display manager.

3. **Public D-Bus service — a proxy process [VERIFIED source]**
   The `org.gnome.ScreenSaver` name is owned by a small activatable service
   (`gnome-shell/js/dbusServices/screensaver/screenSaverService.js`), **not**
   directly by the main Shell process. Its `LockAsync` (lines 34–41) forwards
   to a proxy of **`org.gnome.Shell.ScreenShield`** at the same object path
   `/org/gnome/ScreenSaver` in the main Shell process. If that name is unowned,
   the forwarding call fails and the error is returned to gsd.
   This matches host journal evidence: `gnome-session-service: Could not
   retrieve current screensaver active state: … ServiceUnknown` at login. [VERIFIED host]

4. **Main Shell must first construct the shield — the gate [VERIFIED source]**
   In the main Shell process, `org.gnome.Shell.ScreenShield` is owned by
   `ScreenSaverDBus` (`js/ui/shellDBus.js:518–533`), which is constructed
   **inside the `ScreenShield` constructor** (`js/ui/screenShield.js:90`).
   And the shield is only constructed conditionally in `js/ui/main.js`:

   ```js
   // gnome-shell js/ui/main.js:236-237 (main @ c46d374; identical in gnome-51 @ 80f884e)
   if (LoginManager.canLock())
       screenShield = new ScreenShield.ScreenShield();
   ```

   Otherwise `_handleLockScreenWarning()` (main.js:382–410) touches
   `~/.local/share/gnome-shell/lock-warning-shown` and posts the notification
   *"Screen Lock disabled — Screen Locking requires the GNOME display manager"*.

5. **`canLock()` — the actual DM check [VERIFIED source]**

   ```js
   // gnome-shell js/misc/loginManager.js:38-54
   export function canLock() {
       try {
           const params = GLib.Variant.new('(ss)', ['org.gnome.DisplayManager.Manager', 'Version']);
           const result = Gio.DBus.system.call_sync(
               'org.gnome.DisplayManager',
               '/org/gnome/DisplayManager/Manager',
               'org.freedesktop.DBus.Properties', 'Get', params, …);
           const version = result.deepUnpack()[0].deepUnpack();
           return haveSystemd() && versionCompare('3.5.91', version);
       } catch { return false; }
   }
   ```

   Two conditions: a systemd seat exists (`/run/systemd/seats`), and some
   daemon owning `org.gnome.DisplayManager` answers the `Version` property
   with ≥ 3.5.91. **The check does not ask which DM it is by name** — any
   daemon speaking this interface passes. Today only GDM does.

6. **SDDM fails step 5 by construction [VERIFIED source + host]**
   SDDM registers only `org.freedesktop.DisplayManager`
   (`sddm/src/daemon/DisplayManager.cpp:29–42`, adaptors generated in
   `src/daemon/CMakeLists.txt:43–45` from `data/interfaces/org.freedesktop.DisplayManager*.xml`).
   There is no `org.gnome.DisplayManager` anywhere in the SDDM tree
   (grep-verified, including KDE's `plasma-login-manager` fork @ e84d164).
   Host runtime confirms: on the system bus the only DisplayManager name owned
   is `org.freedesktop.DisplayManager` (sddm, pid 884); querying
   `org.gnome.DisplayManager … Manager.Version` returns *"The name is not
   activatable"*. [VERIFIED host]

7. **Consequences once the shield is absent [VERIFIED source]**
   - `Super+L`: gsd → public ScreenSaver service → proxy to unowned
     `org.gnome.Shell.ScreenShield` → error; nothing locks. The main-shell
     `ScreenSaverDBus.LockAsync` (`shellDBus.js:535–551`, which calls
     `screenShield.lock(true)` and waits for `lock-screen-shown`) is never
     even instantiated.
   - System menu: `js/misc/systemActions.js:352–357` sets the lock action's
     `available` flag to `… && LoginManager.canLock()` — the menu Lock entry
     disappears with the same check. `activateLockScreen()` (line 467) would
     call `Main.screenShield.lock(true)` directly.
   - Idle locking: `ScreenShield._onStatusChanged` (screenShield.js:252–279)
     and the idle inhibitor logic live on the shield object — absent.
   - Suspend locking: shield constructor connects `prepare-for-sleep`
     (screenShield.js:102–104 ← `loginManager.js:119,212–214`, re-emitted from
     logind's `PrepareForSleep`) and `_prepareForSleep` locks if
     `lock-enabled` (screenShield.js:242–250) — absent. Independently, logind
     emits `org.freedesktop.login1.Session.Lock` around sleep actions; the
     shield's session-signal handler (`screenShield.js:151–160`,
     `connectSignal('Lock', () => this.lock(false))`) is likewise absent.
   - Screen *blanking* still works (mutter/gsd-power), but waking goes
     straight to the desktop — there is no authentication barrier. [VERIFIED host:
     `lock-warning-shown` touched 07:29 this boot; journal:
     `Extension …: TypeError: can't access property "_setActive", Main.screenShield is null`]

8. **Unlock path (would-be, if the shield existed) [VERIFIED source]**
   `ScreenShield.lock()` (screenShield.js:680–703) activates the dialog.
   `UnlockDialog` (`js/ui/unlockDialog.js`) constructs a libgdm `Gdm.Client`
   (line 620 in gnome-51) and an `AuthPrompt` in `UNLOCK_ONLY` mode (line 888).
   `ShellUserVerifier._getUserVerifierProxies` (`js/gdm/userVerifier.js:349–389`)
   first calls `client.open_reauthentication_channel(username)`, which calls
   `Manager.OpenReauthenticationChannel` on the system bus, receives the
   address of a **private per-request D-Bus server**, connects to it, and
   creates a `UserVerifier` proxy at `/org/gnome/DisplayManager/Session`
   (libgdm `gdm-client.c:392–469, 778–867`). It then enables extensions
   (`UserVerifierChoiceList`, `UserVerifierCustomJSON`) if present.
   `AuthServices._startService` (`js/gdm/authServices.js:449–473`) calls
   `BeginVerificationForUser(service, username)` for each enabled mechanism —
   service names are hard-coded in Shell: `gdm-password`, `gdm-fingerprint`,
   `gdm-smartcard` (`js/gdm/authServicesLegacy.js:17–19,59–63`) — and answers
   PAM prompts via `AnswerQuery` (`authServicesLegacy.js:99–112`).

### 2.2 Answers to the audit questions (Phase 2)

1. **Which component receives the shortcut?** gnome-settings-daemon's
   media-keys plugin — *not* GNOME Shell. [VERIFIED source §2.1.2]
2. **Which function/interface initiates locking?**
   `org.gnome.ScreenSaver.Lock` (gsd proxy), forwarded by the screensaver
   service process to `org.gnome.Shell.ScreenShield` in the main Shell, ending
   in `ScreenShield.lock(true)`. The menu path calls the same JS method
   directly. [VERIFIED source]
3. **Does Shell check whether GDM is running?** Indirectly, yes — it probes
   `org.gnome.DisplayManager.Manager.Version` over the system bus
   (`canLock()`), which in practice only GDM provides. It does not check a
   process name or unit.
4. **Required service/interface?** `org.gnome.DisplayManager` on the system
   bus must be owned by *some* daemon; for unlock it must additionally
   implement `OpenReauthenticationChannel` and the `UserVerifier` interface
   (see §5). `RegisterSession`/`RegisterDisplay` are called by Shell
   (`loginManager.js:56,74`) but failures are tolerated (unknown-method is
   explicitly logged and ignored).
5. **What does SDDM fail to provide?** The entire `org.gnome.DisplayManager`
   name: no `Manager.Version`, no reauthentication channels, no
   `UserVerifier`, no `LocalDisplayFactory`. SDDM's own
   `org.freedesktop.DisplayManager.Seat/Session.Lock()` methods exist in its
   D-Bus XML but are empty `// TODO: IMPLEMENT` stubs
   (`DisplayManager.cpp:163–165,194–196`) and are unrelated to Shell's probe.
6. **Related to logind session registration?** No. The logind session is
   created identically under both DMs by `pam_systemd` inside the PAM session
   stack (see §4/§6): the host's SDDM-launched GNOME session is a proper
   `org.freedesktop.login1` session (seat0, type wayland, service `sddm`),
   and Shell's `getCurrentSessionProxy()` (via `XDG_SESSION_ID` →
   `/org/freedesktop/login1/session/<id>`) works from it — the shield would
   use it for `SetLockedHint` and Lock/Unlock signals if it existed.
   [VERIFIED source + host]
7. **Different Shell behaviour per DM?** Only via the `canLock()` probe and
   session mode. Session mode itself is DM-independent: `global.session_mode`
   comes from `GNOME_SHELL_SESSION_MODE` (`src/main.c:621`), defaulting to the
   built-in `user` mode when unset/not primary (`js/ui/sessionMode.js:159–161`);
   only GDM's greeter sets `gdm` mode. Under SDDM the session runs in `user`
   mode with `UnlockDialog` available — it is simply never instantiated as a
   shield because of step 4 above.
8. **Under GDM instead:** GDM owns `org.gnome.DisplayManager`, reports
   `Version = PACKAGE_VERSION` (`gdm-manager.c:2725` main / `:2568` gnome-51),
   `canLock()` passes, shield + `ScreenSaverDBus` are created, and unlock goes
   through Manager→reauthentication-channel→session-worker PAM (see §4).
   This is the only configuration GNOME upstream tests; Fedora may still
   document `systemctl enable --force sddm.service` as a way to replace the
   DM, but that does not make GNOME+SDDM a supported combination upstream.
   [VERIFIED source; the `--force` advice is from Fedora's F43 change
   discussion, i.e. packaging documentation, not a support commitment]

### 2.3 Responsibility split (who actually does what)

| Component | Responsibility in locking | DM-dependent? |
|---|---|---|
| **gnome-settings-daemon** (media-keys) | Receives `Super+L`, calls `org.gnome.ScreenSaver.Lock` | No |
| **gnome-settings-daemon** (screensaver-proxy plugin) | Proxies/inhibits idle handling; presence reporting | No |
| **Screensaver service process** (part of gnome-shell) | Public `org.gnome.ScreenSaver` name; forwards to main Shell | No (but fails without main-Shell shield) |
| **GNOME Shell** (`main.js`, `screenShield.js`, `unlockDialog.js`) | Owns shield/dialog UI, idle & suspend locking, `LockedHint` reporting, `Lock`/`Unlock` logind-session signals | **Creates shield only if `canLock()`** |
| **GDM daemon** (`gdm-manager.c`) | Owns `org.gnome.DisplayManager`; `Register*`, `OpenSession`, `OpenReauthenticationChannel`; freezes/thaws bookkeeping per display/session | Yes — the missing piece under SDDM |
| **GDM session worker** (`gdm-session-worker*.c`, per-conversation child) | Privileged PAM conversation (`pam_authenticate`+`pam_acct_mgmt`, **no** `pam_open_session` in reauth mode), relays prompts via `WorkerManager` interface | Yes |
| **libgdm** (`gdm-client.c`) | Client library used **by Shell** (in-process): Manager proxy, reauth channel connection, `UserVerifier` (+ChoiceList/CustomJSON extension) proxies | Shell-side, DM-agnostic |
| **systemd-logind** | Creates sessions (via `pam_systemd`), `LockSession`/`UnlockSession` → `Session.Lock/Unlock` signals, `LockedHint`, `PrepareForSleep`, polkit `org.freedesktop.login1.lock-sessions` (session owner exempt, `logind-session-dbus.c:217–226`) | No |
| **gnome-session** | Session startup/inhibitors; `gsm-presence.c` *monitors* `org.gnome.ScreenSaver.GetActive` for presence status. Its `org.gnome.SessionManager` interface has **no Lock method** (verified in `org.gnome.SessionManager.xml`) | No |
| **PAM** | Password/fingerprint/smartcard verification. Fedora stacks: `gdm-password` ≈ `sddm` for auth (see §6); mechanism service names differ | Service name only |

## 3. Upstream source references

Repositories inspected read-only (shallow clones, 2026-12-16). Default-branch
HEADs verified with `git ls-remote --symref`; the two branches matching the
test host (Fedora 45: gnome-shell/gdm 51.2) were additionally fetched and the
key locking logic diff-checked — **identical** in all cases cited.
[VERIFIED source]

| Repo | Default branch | HEAD inspected | Host-installed |
|---|---|---|---|
| github.com/sddm/sddm | `develop` | `d0937bc` | sddm 0.21.0-16.fc45 (upstream CMake still 0.21.0, tags to v0.21.0) |
| gitlab GNOME/gnome-shell (github.com/GNOME/gdm redirects to gitlab, same for shell) | `main` | `c46d374` (meson 51.1) + `gnome-51` `80f884e` | gnome-shell 51.2-1.fc45 |
| gitlab GNOME/gdm | `main` | `6bb8acf` + `gnome-51` `879cfb0` | gdm 51.2-1.fc45 |
| gitlab GNOME/gnome-session | `main` | `3e0974d` | gnome-session 51.0-1.fc45 |
| gitlab GNOME/gnome-settings-daemon *(supplemental — not in original list, required to trace Super+L)* | `main` | `1273cd1` | (gsd is part of the GNOME stack on host) |
| github.com/systemd/systemd (mirror of freedesktop) | `main` | `59db5db` (263~rc3) | systemd 262.2-1.fc45 |
| github.com/KDE/plasma-login-manager *(supplemental check)* | `master` | `e84d164` | — (not installed; sddm-breeze deps pulled Plasma workspace libs only) |

Key files (line numbers refer to the commits above; gnome-51 verified equal
for the lock gate):

- Shell gate: `js/misc/loginManager.js:38–54` (`canLock`), `:56–92`
  (`registerSessionWithGDM`/`registerDisplayWithGDM`, unknown-method tolerated);
  `js/ui/main.js:236–237` (shield creation), `:371,319` (register calls),
  `:382–410` (warning); `js/misc/systemActions.js:352–357,463–468`;
  `js/ui/screenShield.js:90` (DBus export in constructor), `:102–160`
  (logind PrepareForSleep/Lock/Unlock wiring), `:242–250` (suspend lock),
  `:252–279` (idle lock), `:680–703` (`lock()`).
- Shell D-Bus split: `js/ui/shellDBus.js:518–571` (`ScreenSaverDBus`,
  owns `org.gnome.Shell.ScreenShield`);
  `js/dbusServices/screensaver/screenSaverService.js` (public
  `org.gnome.ScreenSaver` proxy process); interface XML
  `data/dbus-interfaces/org.gnome.ScreenSaver.xml`.
- Unlock client: `js/ui/unlockDialog.js` (`Gdm.Client`, `UNLOCK_ONLY`);
  `js/gdm/userVerifier.js:349–389` (channel acquisition + AccessDenied fallback);
  `js/gdm/authServices.js:449–473` (`BeginVerificationForUser`);
  `js/gdm/authServicesLegacy.js:17–63` (hard-coded mechanism service names).
- GDM server: `daemon/gdm-manager.xml` (entire Manager interface, 17 lines);
  `daemon/gdm-manager.c:838–932` (register handlers), `:1134–1321`
  (reauth channel creation incl. temporary-channel path when the user
  session cgroup is `frozen`, `:1291–1301`); `daemon/gdm-session.xml`
  (`WorkerManager` + `UserVerifier` + extensions + `Greeter` interfaces);
  `daemon/gdm-session.c:1484,1662–1688,1941–1945` (verifier handlers),
  `:3347–3385` (`is_running`/`is_frozen` via cgroup.events);
  `daemon/gdm-session-worker.c:1397–1471` (`pam_authenticate`),
  `:1473–1536` (`pam_acct_mgmt` + reauth override `:1512–1514`),
  `:2424–2484` (`pam_open_session` — login flow only);
  `libgdm/gdm-client.c:392–469,619–764,766–867` (channel + verifier proxies);
  `common/gdm-common.c:337–367,594–609` (`CreateTransientDisplay` switch-user).
- GDM packaging templates: `data/pam-redhat/gdm-{password,fingerprint,smartcard,autologin}.pam` (+auth-substack `.pam.in`).
- SDDM: `src/daemon/DisplayManager.{h,cpp}` (entire `org.freedesktop.DisplayManager`
  surface; `Lock()` TODOs at cpp:163–165,194–196; `SwitchToUser/Guest` TODOs
  cpp:155–161, real `SwitchToGreeter` via `SeatManager.cpp:149–174`);
  `src/daemon/Display.cpp:55–106` (VT allocation), `:400–479` (session start:
  env incl. `XDG_SESSION_CLASS/TYPE`, VT selection, reuse-session via
  logind `UnlockSession`+`ActivateSession` at `:492–495`),
  `:541+` (`slotHelperFinished`);
  `src/helper/backend/PamBackend.cpp:217–292` (PAM services are only
  `sddm`/`sddm-greeter`/`sddm-autologin`; `pam_authenticate`+`acctMgmt` at
  login, `pam_open_session` via helper);
  `src/helper/HelperApp.cpp:160–198,284–299` (session exec as user,
  `closeSession`→`pam_close_session` on exit);
  `src/greeter/UserModel.cpp:70–71,139–140` (faces from home/FacesDir files,
  **no AccountsService usage anywhere in SDDM src** — grep-verified);
  `src/common/VirtualTerminal.h` (`setUpNewVt`/`jumpToVt`).
- logind: `src/login/logind-session-dbus.c:273–300` (Session.Lock/Unlock →
  polkit `lock-sessions`, owner exempt), `:334–364` (`SetLockedHint`, owner-only),
  `:893–928` (`session_send_lock` emits `org.freedesktop.login1.Session.Lock/Unlock`
  signals); `src/login/logind-dbus.c:1470–1519` (`LockSession(s)`),
  `:140–163` (sender-session resolution);
  `src/login/pam_systemd.c:1314,1910,1973` (session registration from PAM,
  `XDG_SESSION_ID` export); `man/org.freedesktop.login1.xml:607–612,1291`.
- gnome-session: `gnome-session/gsm-presence.c:36–38,211–286` (ScreenSaver
  monitoring only); `org.gnome.SessionManager.xml` (no Lock method).

## 4. SDDM versus GDM architectural comparison

| Area | GDM | SDDM | Gap / owner |
|---|---|---|---|
| **Session creation** | Worker (root child) runs PAM (`gdm-password` etc.), `pam_open_session` → `pam_systemd` creates logind session; worker reports logind id back (`SessionOpened`); daemon tracks `GdmSession` per display (`gdm-session.c`, worker state machine `gdm-session-worker.c:2897–2922`) | `sddm-helper` (root) runs PAM service `sddm`, `pam_open_session` → same `pam_systemd` path; daemon tracks `Display` per VT and logind sessions by listing (`Display.cpp:413–430`) | **Compatible today.** Both rely on `pam_systemd` in the PAM session stack; logind session properties (Class/Type/Seat/VTNR) end up equivalent. |
| **Session registration (with DM)** | Shell calls `Manager.RegisterSession`/`RegisterDisplay`; handlers resolve sender → display/session via sender credentials/session-id mapping (`gdm-manager.c:838–932`), record tty, set display managed/registered, quit Plymouth | None. Daemon instead polls logind (`ListSessions`) for reuse/switching (`Display.cpp:413–430`, `SeatManager.cpp:149–174`). Env `XDG_SESSION_PATH`/`XDG_SEAT_PATH` point at SDDM's own `org.freedesktop.DisplayManager` objects (`Display.cpp:451–452`) | Registration is needed only so GDM can (a) freeze/unfreeze and route reauth to the right session worker, (b) quit Plymouth, (c) switch-user bookkeeping. For lock compat, no-op `Register*` suffices (Shell tolerates failure). **Compat service.** |
| **PAM authentication (login)** | Worker PAM conversation relayed to greeter via `WorkerManager`↔`UserVerifier` (worker↔daemon synchronous queries, daemon→greeter async signals, `gdm-session.xml`) | Helper PAM conversation relayed to QML greeter over a private Unix socket (`HelperApp::request`, `PamBackend::converse`); mechanisms are whatever the `sddm` PAM stack prompts | Equivalent capability, different transports. SDDM greeter already handles password prompts (and fingerprint only if the `sddm` PAM stack includes it — on this host it does not, see §6). |
| **Unlock authentication** | Shell (via libgdm) → `Manager.OpenReauthenticationChannel(user)` → private D-Bus server (existing session worker, or temporary daemon channel if session cgroup frozen) → `UserVerifier.BeginVerificationForUser("gdm-password", user)` → worker `pam_authenticate`+`pam_acct_mgmt`, **reauth override skips authorization failure** (`gdm-session-worker.c:1512`), **no** `pam_open_session` | **Nothing.** No `org.gnome.DisplayManager`, no verifier, no reauth PAM service | **The core gap.** Fix belongs in a compat component (§7): implement Manager + private channel + UserVerifier backed by PAM workers using unlock-specific PAM services mapped from Shell's wire names. |
| **Session lifecycle** | `GdmSession` state machine around worker jobs; display teardown restarts greeter; timed/autologin; conflicting-session handling (`Greeter.StopConflictingSession`) | `Display` objects per seat/VT; helper exit → `slotHelperFinished` → `Display::stop` → seat jumps to last display or recreates greeter (`Seat.cpp:113–133`) | Compatible for single-seat desktop use. Multi-seat logic exists in both, thinner in SDDM. |
| **Wayland session launching** | Greeter = nested mutter (`gnome-login` session); user session via worker with env built in `gdm-session.c` (`XDG_SESSION_TYPE` at :3000), session registered with logind as class `user` | Greeter compositor configurable (`Wayland.CompositorCommand`, default `weston --shell=kiosk` per sddm.conf docs/man); user session via `/etc/sddm/wayland-session` wrapper → session `Exec` (`Display.cpp:447–479`); env `XDG_SESSION_TYPE/CLASS/VTNR/SEAT` set explicitly | **Works today** (verified on host: GNOME Wayland session via SDDM/Weston). Difference is cosmetic/operational only. |
| **VT management** | VT allocated in worker `set_up_for_new_vt` (`gdm-session-worker.c:2358,2437–2444`, `VT_ACTIVATE` ioctl at :1169) when seat0 has VTs; display↔tty tracked (`display-device`) | Daemon allocates: `fetchAvailableVt`/`setUpNewVt` (`Display.cpp:79–88,119–137`), new VT when greeter and session compositors differ (`:437–442`), `jumpToVt` on stop/reuse | Compatible. Both end with session on its own VT, greeter on another. |
| **logind integration** | Listens seat/session signals; `get_display_and_details_for_bus_sender` maps D-Bus sender → logind session/seat/display (`gdm-manager.c:1261` etc.); session freeze observable via cgroup.events | Listens `SeatNew/Removed`, `SecureAttentionKey` (`SeatManager.cpp:118–120,176–194`); queries `ListSessions`/`GetSeat` for reuse, greeter activation, tty-in-use (`Display.cpp:60–88`) | SDDM's logind use is sufficient for launching/switching; it lacks sender→session mapping needed to *validate* reauth callers — compat service must add it (via logind `GetSessionByPID` on sender pid, as GDM does). |
| **User switching** | Shell menu/unlock "Switch User" → `gdm_goto_login_session_sync` → `LocalDisplayFactory.CreateTransientDisplay` (`gdm-common.c:337–367`) → new greeter display on new VT, old session locked+kept running | From greeter: login starts a second `Display` on a new VT while first session keeps running; reuse logic reactivates existing session with logind `UnlockSession`+`ActivateSession` (`Display.cpp:492–495`). From within session: Shell's switch-user calls the GDM factory (absent → fails). SDDM `Seat.SwitchToUser` D-Bus method is a TODO stub, but `Seat.SwitchToGreeter` is implemented (`SeatManager.cpp:149–174`: activates existing `sddm-greeter` logind session or creates a display) | Gap is only the *entry point* from GNOME. Compat service can implement `CreateTransientDisplay` by calling SDDM's `Seat.SwitchToGreeter`. |
| **Screen-lock integration** | Shield created (`canLock` true); GDM additionally *freezes* the user session cgroup while locked (observed via `gdm_session_is_frozen` reading `cgroup.events`, `gdm-session.c:3356–3385`; who writes `cgroup.freeze` was **not found** in GDM/logind/Shell sources inspected — see §10) and routes reauth to a temporary channel in that case | No shield (this audit's bug); SDDM `Session.Lock()`/`Seat.Lock()` are empty TODOs | **Core gap, §2.** Freeze semantics are part of GDM's security model (prevent locked-session process injection); a compat design must decide how to replicate or why mutter's grab suffices (§8). |
| **Suspend/resume** | Shell locks on `PrepareForSleep` (shield) and on logind `Lock` broadcast from logind's sleep action (`logind-action.c:388` `session_send_lock_all`); resume → unlock dialog via reauth channel | Same logind signals exist, but no shield to receive them → resume straight to desktop. SDDM `PowerManager` (UPower/logind backends) only issues power actions from the greeter; it does not lock sessions | Fixed automatically once shield exists; no SDDM change needed for suspend path. |
| **Multi-user / multi-seat** | Multiple displays/sessions per seat, transient displays, seat tracking in manager; headless sessions (`gnome-headless-session@`) | Multiple `Display`s per `Seat`, seats created from logind `SeatNew` when `CanGraphical` (`SeatManager.cpp:182–194`); no headless-session concept | Comparable for the desktop single-seat case; headless/remote login is GDM-only functionality (optional, §5). |
| **Session termination** | Worker `pam_close_session`, session stopped signal → display teardown, greeter restart per config | Helper destructor `closeSession()` → `pam_close_session` (`HelperApp.cpp:284–292`), `Display::stop` → seat VT jump or new greeter (`Seat.cpp:113–133`) | Compatible. [HYPOTHESIS] Edge cases (session killed -9, helper death) differ in cleanup timing; not lock-relevant. |

## 5. Missing interfaces and functionality under SDDM

Categorised by necessity for the stated goal (native GNOME lock under SDDM):

**Mandatory for `Super+L` + unlock to work:**

1. `org.gnome.DisplayManager` name ownership on the system bus (root-owned;
   existing Fedora policy `/usr/share/dbus-1/system.d/gdm.conf` already
   permits root to own it while the `gdm` package is installed).
2. `org.gnome.DisplayManager.Manager` at `/org/gnome/DisplayManager/Manager`:
   - `Version` property (string) ≥ `3.5.91` — the `canLock()` gate.
     (Report a protocol-level version, e.g. `3.6.0`, not a fake GDM version.)
   - `OpenReauthenticationChannel(username) → address` — creates a private
     D-Bus server, validates sender (uid == username, sender pid in an active
     graphical logind session of that user), returns its address.
   - `RegisterSession` / `RegisterDisplay` — no-op success is sufficient for
     Shell (it tolerates `UNKNOWN_METHOD`); real bookkeeping only needed if
     freeze semantics are replicated.
3. `org.gnome.DisplayManager.UserVerifier` on the private channel object
   (`/org/gnome/DisplayManager/Session`): `BeginVerification`,
   `BeginVerificationForUser`, `AnswerQuery`, `Cancel`, `EnableExtensions`;
   signals `ConversationStarted/Stopped`, `SecretInfoQuery`, `InfoQuery`,
   `Info`, `Problem`, `VerificationComplete/Failed`, `ServiceUnavailable`,
   `Reset`, `ReauthenticationStarted`.
4. A privileged PAM broker behind the verifier: per-conversation worker
   child doing `pam_start` (mapped service, §7), `pam_authenticate`
   (with `PAM_DISALLOW_NULL_AUTHTOK` when a password is required, mirroring
   `gdm-session-worker.c:1409–1414`), `pam_acct_mgmt` (reauth override
   mirroring `:1512–1514`), **no** `pam_open_session`/`pam_setcred` session
   establishment, conversation prompts relayed as
   `SecretInfoQuery`/`InfoQuery` with answers awaited via `AnswerQuery`.
5. Mechanism mapping for Shell's wire service names:
   `gdm-password` (mandatory), `gdm-fingerprint` (Fedora: supported by
   installed PAM stack, §6), `gdm-smartcard` (optional; return
   `ServiceUnavailable` cleanly if unsupported — Shell degrades gracefully,
   `authServices.js:461–465`).
6. System-bus D-Bus policy for the new name's `Manager` methods actually
   used by unprivileged session processes (`Properties.Get`,
   `RegisterSession`, `RegisterDisplay`, `OpenReauthenticationChannel`),
   while keeping the private channel off the system bus entirely.

**Required for full parity (user switching), not for lock itself:**

7. `org.gnome.DisplayManager.LocalDisplayFactory.CreateTransientDisplay() → (object path)`
   at `/org/gnome/DisplayManager/LocalDisplayFactory`, implemented as:
   validate sender, then call SDDM `org.freedesktop.DisplayManager.Seat.SwitchToGreeter`
   (implemented upstream, `SeatManager.cpp:149–174`). Without it, GNOME's
   "Switch User" menu/unlock button fails under SDDM.

**Optional / GDM-only (explicitly out of scope for the MVP):**

8. `Manager.OpenSession` (greeter login-session channel; Shell user sessions
   never call it — stub with `AccessDenied`).
9. `UserVerifier.ChoiceList` / `CustomJSON` extensions (SSSD switchable-auth,
   cloud/enterprise mechanisms; Shell falls back gracefully without them for
   the legacy password/fingerprint/smartcard mechanisms).
10. `Greeter` interface (`SelectUser`, `BeginAutoLogin`,
    `GetTimedLoginDetails`, `StartSessionWhenReady`…) — only used by the
    GDM greeter (Shell in `gdm` mode), which SDDM replaces with its own QML
    greeter. Not needed.
11. Remote/headless displays (`RemoteDisplayFactory`, `gnome-headless-session@`),
    timed login, initial-setup mode integration. Out of scope.

**Not needed at all:** any change to SDDM's greeter, QML theming, VNC/X11
greeter backends, or to GNOME Shell/gnome-session/logind. `org.gnome.SessionManager`
has no Lock method and needs none; logind already emits everything the shield
consumes once it exists.

## 6. Fedora-specific considerations

All items below inspected read-only on the test host (Fedora 45 Workstation,
`gnome-shell/gdm 51.2`, `gnome-session 51.0`, `sddm 0.21.0-16.fc45`,
`systemd 262.2`). [VERIFIED host]

- **Packaging:** `sddm` ships PAM files in `/etc/pam.d/sddm{,-autologin,-greeter}`,
  unit `/usr/lib/systemd/system/sddm.service` (`Alias=display-manager.service`,
  `EnvironmentFile=-/etc/sysconfig/sddm` with `QML_DISABLE_DISK_CACHE=1`),
  D-Bus policy `/usr/share/dbus-1/system.d/org.freedesktop.DisplayManager-sddm.conf`
  (root may own `org.freedesktop.DisplayManager`; default may send
  `Properties/Introspectable/DisplayManager[.Seat|.Session]`).
  `gdm` ships PAM in `/usr/lib/pam.d/gdm-*` (10 services incl.
  `gdm-password`, `gdm-fingerprint`, `gdm-smartcard`, switchable-auth
  substacks that `include password-auth`/`fingerprint-auth` then
  `required pam_deny.so`), unit with `BusName=org.gnome.DisplayManager`,
  `KeyringMode=shared`, and policy `/usr/share/dbus-1/system.d/gdm.conf`
  (root may own `org.gnome.DisplayManager`; default context may send
  `Manager`, `Properties`, `Introspectable`, limited `Display` getters and
  `LocalDisplayFactory.CreateTransientDisplay`; `Session` interface denied
  on the system bus — verifier objects live on private buses).
  **Implication:** a compat daemon can reuse the *name* today only because
  the `gdm` package is installed; a distributable compat package must ship
  its own D-Bus policy (and must not depend on the `gdm` package's policy
  file or PAM files surviving — Fedora users who remove GDM would lose
  `/usr/lib/pam.d/gdm-*`).
- **PAM stacks are effectively identical for password auth:**
  `/etc/pam.d/sddm` and `/usr/lib/pam.d/gdm-password` both do
  `pam_selinux_permit` → `password-auth` substack → `pam_gnome_keyring` +
  `pam_oo7` (sddm additionally tries kwallet5/kwallet), account via
  `password-auth`, session via `password-auth` (which includes
  `pam_systemd.so`, hence logind session creation) + keyring/oo7
  `auto_start`. Host journal confirms the consequence: under SDDM login,
  *"Successfully sent secret to oo7 daemon"* and *"Unlocked keyring 'login'"*
  — keyring behaviour is already at parity. The only difference is the PAM
  **service name** bound to the conversation (`sddm` vs `gdm-password`) and
  the broker on top of it.
- **Fingerprint:** host `authselect current` = `local` profile with
  `with-fingerprint` enabled; `fingerprint-auth` stack exists and
  `gdm-fingerprint` PAM service is installed. SDDM's login stack
  (`password-auth` only) does **not** offer fingerprint at the SDDM greeter
  on this host. For unlock, a compat service mapping Shell's
  `gdm-fingerprint` wire name to a fingerprint PAM service would restore
  parity *at unlock* even though greeter fingerprint login remains absent —
  worth stating in user documentation.
- **SELinux:** no `sddm-selinux` package exists in F45 repos (repoquery
  empty); both daemons and `sddm-helper` run confined as
  `system_u:system_r:xdm_t` on this host (`ps -Z`), i.e. they share the
  targeted policy's XDM domain (file contexts cover both binaries), and the
  helper successfully performs `pam_unix` authentication in that domain.
  A *separate* compat binary would need file-context assignment to
  `xdm_exec_t` (via a compat-selinux subpackage or a `selinux-policy`
  addition) plus rules for: creating unix sockets under `/run/...`,
  connecting to logind/fprintd/polkit on the system bus, reading
  `/etc/shadow` via PAM (already exercised by `sddm-helper` in `xdm_t`),
  and being connected-to by `gnome-shell` (Workstation users are
  `unconfined_t`, so connect checks pass there; confined-user spins need
  testing). Implementing the broker *inside* the existing `sddm`/`sddm-helper`
  binaries avoids new file contexts entirely — a point in favour of
  Option A in §7 for Fedora specifically.
- **AccountsService:** `accountsservice-26.27.3` installed. GDM's greeter
  (Shell in gdm mode) consumes it for user list/avatars/language/session
  memory. SDDM does not use it at all (passwd + face.icon files,
  `UserModel.cpp`). This does not affect locking (unlock dialog identifies
  the user from AccountsService on the *Shell* side, DM-independent), but
  avatar/language parity at the login screen is a separate gap if ever
  desired. Out of scope here.
- **Session definitions:** `/usr/share/wayland-sessions/gnome.desktop`
  (`Exec=/usr/bin/gnome-session`; Fedora's `-Dx11=false` build, no X11
  GNOME session), `plasma.desktop` also present on this host.
  `/usr/share/gnome-shell/modes/` ships only `initial-setup.json` externally;
  `user`/`gdm`/`unlock-dialog` modes are built into Shell
  (`sessionMode.js:21–102`). Nothing DM-specific to patch in packaging.
- **Units:** `gdm.service` declares `BusName=org.gnome.DisplayManager`
  (systemd mediates name ownership) — a compat daemon should do the same
  (`Type=dbus`) and declare `Conflicts=gdm.service` so enabling both is a
  systemd-visible error rather than a silent name fight. `sddm.service`
  has `Alias=display-manager.service`; whichever is enabled wins the alias.

## 7. Proposed architecture

### 7.1 Options considered

**Option A — Implement inside an SDDM fork.**
Add to the daemon: `org.gnome.DisplayManager` registration beside the
existing `org.freedesktop.DisplayManager` one (`DisplayManager.cpp:35–42`
pattern), a `Manager` object (adaptors from a new
`org.gnome.DisplayManager.xml`/`Manager.xml`), verifier objects, and a new
`sddm-helper` mode for unlock PAM conversations (helper socket protocol
extended with an unlock request type, mirroring how `HelperApp::request`
already relays PAM prompts).
Pros: single piece of software owns displays/sessions/logind mapping
(sender validation can reuse `Display`↔logind-session knowledge, cf. reuse
logic `Display.cpp:413–430`); SELinux file contexts already correct on
Fedora; one fewer daemon to lifecycle-manage; upstreamable in principle.
Cons: QtDBus private-server support (`QDBusServer` on unix sockets with
per-connection credential checks) is far less battle-tested than GDBus;
the daemon's event loop must not block on PAM (worker threads/processes
needed either way); GNOME-specific code in a KDE-governed project needs
upstream buy-in [HYPOTHESIS — untested]; every Fedora SDDM update loses the
fork unless carried as patches.

**Option B — Separate compatibility daemon (RECOMMENDED for MVP).**
A small C/GLib daemon, `sddm-gnome-compat`, shipped as its own Fedora
package (daemon + PAM files + D-Bus policy + unit + SELinux contexts),
entirely additive: SDDM and Shell untouched, rollback = disable one service.
Pros: GDBusServer/GDBusCodegen give the private reauth channel and
`UserVerifier` skeletons almost for free (interface XMLs already exist in
GDM's repo); testable without touching the DM; reusable in principle with
LightDM/greetd; failure/blast radius isolated from the greeter and session
launch path. Cons: new root daemon to maintain; Fedora SELinux packaging
work (§6); must coordinate switch-user via SDDM's existing D-Bus surface
(fine — `Seat.SwitchToGreeter` is implemented).

**Option C — Patch GNOME Shell (remove `canLock()`, local PAM).**
Rejected. Shell runs unprivileged and cannot perform PAM itself; this still
needs a privileged PAM broker, *plus* a forked Shell rebased every release,
plus replacing the libgdm verifier machinery in JS. Strictly more work than
B for a worse maintenance story. (Also violates the "avoid heavily modified
Shell fork" priority.)

**Option D — Base the fork on KDE `plasma-login-manager` instead of SDDM.**
Checked: its `develop`-equivalent (`master` @ e84d164) contains **no**
`org.gnome.DisplayManager` implementation either (grep-verified), so it
saves nothing today; switching bases would also change the greeter the
user wants to keep. Revisit only if KDE upstreams the interface there.

### 7.2 Option B design (minimum viable, in dependency order)

```
GNOME Shell (user session, unmodified)
  │  canLock(): Properties.Get Version ──────────────┐
  │  RegisterSession/RegisterDisplay (no-op ok)      │
  │  unlock: Gdm.Client ──OpenReauthenticationChannel│
  ▼                                                  ▼
sddm-gnome-compat (root, system bus: org.gnome.DisplayManager)
  │  Manager: Version="3.6.0", Register* no-op,
  │           OpenReauthenticationChannel(user)  ──► validate sender:
  │             peer uid == getpwnam(user).uid AND
  │             logind GetSessionByPID(sender pid) is that user's
  │             graphical session (Class=user, Seat=seat0)
  │  LocalDisplayFactory.CreateTransientDisplay ──► org.freedesktop.DisplayManager
  │             Seat.SwitchToGreeter(seat0)  (best-effort, §5.7)
  │  spawns GDBusServer on unix:/run/sddm-gnome-compat/reauth/<rand>.sock
  ▼  returns address
Shell connects to private bus ─► UserVerifier @ /org/gnome/DisplayManager/Session
  │  BeginVerificationForUser("gdm-password", user)
  ▼
compat daemon forks worker child (root, per conversation):
  pam_start(mapped_service, user) → pam_authenticate → pam_acct_mgmt
  conversation ←→ daemon via socketpair (prompts/answers mirrored to
  SecretInfoQuery/InfoQuery signals; answers via AnswerQuery)
  → VerificationComplete/Failed signal; worker exits, passwords wiped.
```

Key design decisions and rationale:

- **Always create a fresh private channel** (GDM's "temporary" path,
  `gdm-manager.c:1310–1319`) instead of GDM's existing-session-worker path
  (`:1291–1298`). Simpler, uniform, no need to hold a worker inside the
  user session for its lifetime; the daemon is already root and can fork
  PAM workers on demand. The frozen-cgroup special case disappears with it
  (see §8 for the security trade-off discussion).
- **PAM service mapping (wire → local):** `gdm-password` →
  `sddm-gnome-unlock` (new file shipped by the compat package:
  `auth/account substack password-auth`, **no session stack** — reauth must
  not open a second logind session or re-run keyring auto-start);
  `gdm-fingerprint` → `sddm-gnome-unlock-fingerprint`
  (`fingerprint-auth` substack) in phase 2; `gdm-smartcard` → phase 3 or
  clean `ServiceUnavailable`. Shipping own PAM names avoids depending on
  the `gdm` package's `/usr/lib/pam.d/gdm-*` files surviving a GDM removal.
- **Worker model:** fork per conversation (like GDM's `GdmSessionWorkerJob`,
  `gdm-session.c:2426–2464`), worker talks to daemon over a socketpair with
  a tiny framed protocol (prompt/response/result), daemon owns all D-Bus.
  Worker stays root during the (short) conversation — same posture as
  `sddm-helper` — and is killed on cancel/timeout. Passwords exist only in
  worker+daemon memory, `explicit_bzero` after `pam_end`/answer delivery.
- **Concurrency:** Shell starts enabled mechanisms in parallel
  (`authServices.js:419–426`); support N concurrent conversations per
  channel keyed by service name; `Cancel()` kills all workers for the
  channel; first `VerificationComplete` wins (Shell cancels the rest).
- **Channel lifecycle:** idle timeout (e.g. 120 s, mirroring Shell's
  unlock-dialog escape), close on client disconnect, socket dir
  `/run/sddm-gnome-compat/reauth/` mode 0755 root, socket file 0660
  root:<user's primary group> is *not* sufficient — rely on GDBusServer
  `AUTH EXTERNAL` credential check (peer uid must equal target uid) at
  accept time, before exporting any object. One channel per
  (pid, uid, username); rate-limit channel creation per uid.
- **System-bus policy** (new file, modelled on `gdm.conf`): root owns the
  name; default context may send `Properties`, `Introspectable`, and
  `Manager` members `RegisterSession`, `RegisterDisplay`,
  `OpenReauthenticationChannel`; `LocalDisplayFactory.CreateTransientDisplay`;
  everything else denied by default. Sender validation inside
  `OpenReauthenticationChannel` is the real control; the policy is defence
  in depth.
- **systemd unit:** `Type=dbus BusName=org.gnome.DisplayManager`,
  `After=dbus.service systemd-logind.service`,
  `WantedBy=graphical.target`, `Conflicts=gdm.service`,
  `Restart=on-failure`. If the name is already owned at startup (GDM
  running), exit with a clear log line instead of fighting — `enable --force`
  semantics must remain the operator's explicit choice.
- **Config toggle:** `/etc/sddm-gnome-compat.conf` with at least
  `EnabledMechanisms=password[,fingerprint,smartcard]`. Default: password
  only. The daemon must be safe to leave installed-but-disabled.

### 7.3 Phasing

1. **Phase 1 (MVP):** Manager + Version + Register stubs +
   OpenReauthenticationChannel + UserVerifier password mechanism +
   worker PAM broker + D-Bus policy + unit. No SDDM changes. Exit criteria
   in §9.
2. **Phase 2:** fingerprint mechanism; `CreateTransientDisplay` →
   SDDM `SwitchToGreeter`; SELinux contexts hardened/tested on Fedora
   Workstation; packaging (spec, subpackage for SELinux policy if needed).
3. **Phase 3 (optional):** smartcard + ChoiceList/CustomJSON extensions;
   upstream discussion with SDDM (Option A) using the proven daemon as the
   reference implementation; consider AccountsService greeter parity
   separately (out of scope here).

## 8. Security considerations

- **New root attack surface.** The compat daemon accepts password attempts
  over D-Bus and runs PAM as root. This is the same trust class as GDM's
  daemon/worker and `sddm-helper`, but it is *new code* — keep it small,
  no password logging, audit via PAM's own logging (`pam_unix` logs to
  authpriv), and fail closed (any internal error → `VerificationFailed` /
  `ServiceUnavailable`, never success).
- **Sender authentication (the critical control).** `OpenReauthenticationChannel`
  must verify, using kernel-verified credentials (not claimed strings):
  peer uid == target user's uid, and peer pid belongs to a logind session
  owned by that user with `Class=user` on a graphical seat (via logind
  `GetSessionByPID`, following GDM's sender-resolution approach in
  `gdm-manager.c:1261` / `get_display_and_details_for_bus_sender`).
  The private-bus accept path must re-check peer uid == target uid.
  Without this, any local user/process could drive PAM attempts for
  another account or bypass attempt accounting.
- **Locked-session integrity.** GDM additionally *freezes* the user
  session cgroup while locked (detected via `cgroup.events frozen`,
  `gdm-session.c:3356–3385`) so locked-session processes cannot interfere
  with the unlock flow, and routes reauth around the frozen worker.
  [UNRESOLVED: no code writing `cgroup.freeze=1` was found in the inspected
  GDM daemon, gnome-shell JS/C, gnome-session, or logind sources — setter
  still to be identified, possibly systemd core via `org.freedesktop.login1`
  session-freeze handling not in the sparse checkout.]
  For the compat design: Shell's lock grab (modal `LOCK_SCREEN` action mode,
  clipboard clearing in `screenShield.js:688–692`, input redirection to the
  dialog) is the primary barrier, as it is for e.g. KScreenlocker's greeter
  process model. Whether to also freeze the session cgroup (via systemd
  `FreezeUnit` on the session scope from the compat daemon when it sees
  `LockedHint` go true, thawing on successful reauth) is an explicit
  design decision for implementation phase — freezing complicates worker
  placement (worker must live outside the frozen cgroup: daemon-spawned
  children are, session children are not) and must be tested against
  Shell's own unlock-dialog responsiveness (Shell itself must not be frozen,
  or must be thawed selectively — GDM/GNOME evidently handle this somehow;
  copying that behaviour requires identifying the freeze setter first).
- **PAM specifics:** unlock must use `PAM_DISALLOW_NULL_AUTHTOK` for the
  password mechanism (mirror `gdm-session-worker.c:1409–1411`), must call
  `pam_acct_mgmt` (expired-account handling: GDM's reauth override
  `gdm-session-worker.c:1512–1514` forces SUCCESS after acct_mgmt for
  reauth — replicate deliberately or document divergence), must **not**
  call `pam_open_session`/`pam_setcred` (no second logind session, no
  keyring re-unlock side effects), and should end the PAM handle on every
  path (`pam_end`). `pam_faildelay`/`pam_faillock` behaviour comes from the
  PAM stack itself; the daemon additionally caps attempts per channel.
- **Availability / lockout risk.** If the compat daemon dies while a
  session is locked, unlock is impossible until it is restarted from a tty
  (same failure class as a GDM crash at the lock screen). Mitigations:
  worker-per-conversation isolation (PAM module crash kills the worker,
  not the daemon), `Restart=on-failure`, no state held only in memory
  across conversations, and documentation of the tty rescue path.
  Conversely the daemon must never be able to *unlock* a session by
  sending logind `Unlock` — it doesn't need that call; Shell deactivates
  itself on `VerificationComplete`.
- **DoS:** bound concurrent channels/workers per uid and globally; socket
  directory cleanup on startup (stale sockets from crashes); worker
  wall-clock timeouts; channel idle timeout.
- **SELinux:** daemon + workers should run in the existing `xdm_t` domain
  on Fedora (§6) rather than a new unconfined service domain; new file
  contexts needed for the binary (→`xdm_exec_t`) and for
  `/run/sddm-gnome-compat/**` runtime sockets. Workers must not be able to
  connect back to the system bus beyond logind/fprintd/polkit needs.
- **Information leakage:** PAM prompt strings (e.g. fingerprint failure
  reasons) go only to the owning session's client; error messages must not
  distinguish unknown-user from wrong-password (mirror
  `gdm-session-worker.c:1444–1456`).

## 9. Testing strategy

Implemented in a VM or on a sacrificial Fedora install only (never first
on the daily host drive; the current host is already the SDDM test case
and must stay roll-backable to GDM at all times):

1. **Protocol unit tests:** fake Shell-side client (python-gi/GDBus or a
   small C helper using libgdm itself — `GdmClient` is the real client
   Shell uses, so test with it directly):
   `Properties.Get Version` ≥ 3.5.91; `RegisterSession/RegisterDisplay`
   return success; `OpenReauthenticationChannel` happy path + wrong-uid
   denied + non-graphical-session caller denied + nonexistent user denied;
   private-bus peer-uid enforcement; `EnableExtensions` with Shell's
   default list doesn't error.
2. **PAM broker tests:** correct password → `VerificationComplete`;
   wrong password → `VerificationFailed` + retry allowed; empty password
   rejected (`DISALLOW_NULL_AUTHTOK`); expired account behaviour matches
   the chosen reauth policy; `Cancel` mid-conversation kills worker and
   emits `ConversationStopped`; worker killed mid-conversation → clean
   failure, daemon survives; 3 concurrent mechanisms (password+fingerprint+
   bogus smartcard) → first success wins, others cancelled.
3. **End-to-end GNOME (VM, Fedora Workstation + SDDM + compat):**
   login via SDDM greeter → no "Screen Lock disabled" notification →
   `lock-warning-shown` file *absent* → `Super+L` locks → unlock with
   password works → idle auto-lock (`lock-delay`) works → lid-close/
   suspend locks and resume requires password → `loginctl lock-session`
   locks → LockedHint visible to other clients while locked →
   clipboard cleared on lock → switch-user from menu and from unlock
   dialog both reach SDDM greeter and back.
4. **Negative/robustness:** compat daemon stopped while session locked
   (document rescue), daemon restarted; GDM enabled instead (compat must
   refuse/fail cleanly on name conflict, unit `Conflicts=`); SDDM greeter
   theming unchanged (regression: custom QML themes still apply);
   fingerprint-only and password-only mechanism configs.
5. **Fedora packaging tests:** clean install/enable/disable/remove cycle;
   `dnf update` survival (compat files not owned by sddm/gdm packages);
   SELinux enforcing boot with compat active (no AVC denials in
   `ausearch -m avc` for the unlock flow); boot with only `sddm` PAM
   stack present (simulate GDM package removal in VM: compat's own PAM
   files must suffice).
6. **Rollback drill:** from tty, `systemctl disable sddm-gnome-compat sddm;
   systemctl enable gdm; reboot` restores stock behaviour.

## 10. Estimated implementation complexity and risks

| Component | Estimate | Notes |
|---|---|---|
| Manager + Version + Register stubs + D-Bus policy | 0.5 day | Trivial; policy modelled on `gdm.conf`. |
| OpenReauthenticationChannel (sender validation via logind, GDBusServer lifecycle) | 1–2 days | The subtle part is sender→session resolution and accept-time credential checks, not the socket code. |
| UserVerifier + PAM worker (password) | 2–3 days | Conversation relay state machine; GDM's worker is the reference (its PAM core is ~200 lines of the flow in §2/§4 plus job plumbing). |
| Fingerprint mechanism | +1 day | Mostly PAM service mapping + prompt quirks (`pam_fprintd` binary-prompt handling); Shell already drives the UX. |
| Smartcard / ChoiceList / CustomJSON | +2–4 days, optional | Only if enterprise mechanisms are required; defer. |
| `CreateTransientDisplay` → SDDM switch | 0.5 day | One validated D-Bus call; semantics (new VT vs existing greeter) to confirm in testing. |
| Fedora packaging (spec, PAM files, unit, D-Bus policy, SELinux contexts/module) | 1–3 days | SELinux socket labelling for private buses is the long pole; xdm_t reuse likely minimises it. |
| VM/e2e test matrix (§9) | 2–3 days | Mostly elapsed time in reboot/login cycles. |
| **Total MVP (password, Fedora)** | **~4–8 developer-days** | Excluding upstream review cycles. |

| Risk | Likelihood / impact | Mitigation |
|---|---|---|
| Wire-protocol drift: Shell's auth stack is being refactored (`authServices*.js` on main vs gnome-51 legacy paths; reauth channel itself dates to GNOME 3.36 and is stable, but extensions/mechanism negotiation evolve) | Medium / Medium | Implement against libgdm's public client behaviour, not Shell JS internals; pin tests to installed Shell; tolerate unknown extensions with no-op `EnableExtensions`. [VERIFIED source: both main and gnome-51 use the same channel + `BeginVerificationForUser` flow] |
| Freeze semantics unknown (who sets `cgroup.freeze`, whether compat must) | Medium / Medium | [UNRESOLVED §8] Identify setter before locking design; MVP can ship without freeze (mutter grab + private worker) with documented residual risk, add freeze once understood. |
| Sender-validation edge cases (sender pid reuse, sessionless callers, greeter-context callers) | Medium / High if wrong | Kernel credentials only; fail closed; test matrix §9.2. GDM's own resolver (`get_display_and_details_for_bus_sender`) is the reference behaviour to mirror, including its `AccessDenied` when no session is found (Shell falls back to system-bus verifier only when *not* reauth-only, `userVerifier.js:359–365` — for unlock reauth-only there is no fallback, so compat must get the primary path right). |
| Name collision with a future SDDM/plasma-login-manager implementation, or with GDM enabled simultaneously | Low / Medium | Unit `Conflicts=gdm.service`; startup ownership check with clear log; long-term, upstream the implementation into SDDM (Option A) and retire the shim. |
| SELinux denials in confined-user spins (Workstation is unconfined_t, so MVP testing there may miss them) | Medium / Medium | Test on Fedora KDE/Spins with confined users if targeted beyond Workstation; ship contexts with the package. |
| Upstream acceptance (SDDM maintainers taking a GNOME-specific PAM broker; GNOME's stance on non-GDM lock support) | Unknown / Low for local fork | Separate daemon keeps the question decoupled: it is useful with any DM lacking the interface and can be dropped if upstream absorbs it. |
| PAM service-name portability beyond Fedora (`gdm-password` stack contents differ per distro; some ship PAM config in `/etc/pam.d`, newer Fedora in `/usr/lib/pam.d`) | Medium / Low | Compat ships its own PAM service files referencing the distro's `password-auth`/`fingerprint-auth` substacks where present, with documented fallbacks; MVP validated on Fedora first per scope. |

### Unresolved questions (need runtime/implementation-phase answers)

1. Who writes `cgroup.freeze=1` for a locked GNOME session (GDM daemon,
   logind core via session scope, or Shell C code)? Not found in the
   inspected GDM daemon, gnome-shell (JS+C), gnome-session, or logind
   sources. Determines whether compat needs freeze/thaw symmetry (§8).
2. Exact logind `Session.State`/`LockedHint` values while locked, and
   `GetSessionByPID(shell_pid)` reliability from a root daemon (cgroup
   walk) — needed to finalise sender validation rules.
3. Does Shell's unlock flow ever call `Manager.OpenSession` or the
   system-bus verifier fallback from a *user* session (vs only greeter),
   i.e. is a system-bus `UserVerifier` object also required, or is the
   private channel sufficient in all unlock paths? Source says private
   channel for `reauthOnly`; needs a runtime trace (D-Bus monitoring in
   VM) to confirm no other call sites fire during unlock/reauth prompts
   (e.g. `org.gnome.settings-daemon.plugins...` reauthentication for
   Settings unlock uses logind/polkit, a separate path — verify it does
   not also expect `org.gnome.DisplayManager`).
4. Physical `Super+L` observation on the current host under SDDM (user
   keypress + resulting gsd warning in journal) — source and passive
   runtime evidence are already conclusive (§2.1.7), but the literal
   keypress test was not performed during this audit per its
   no-experiment constraint.
5. QtDBus `QDBusServer` maturity for Option A (only relevant if the
   in-SDDM route is chosen later).
