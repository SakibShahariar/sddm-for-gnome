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
| **GDM daemon** (`gdm-manager.c`) | Owns `org.gnome.DisplayManager`; `Register*`, `OpenSession`, `OpenReauthenticationChannel`; routes reauth around sleep/homed-frozen sessions (does **not** freeze on lock — corrected Phase 2.1, §19) | Yes — the missing piece under SDDM |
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
| **Session registration (with DM)** | Shell calls `Manager.RegisterSession`/`RegisterDisplay`; handlers resolve sender → display/session via sender credentials/session-id mapping (`gdm-manager.c:838–932`), record tty, set display managed/registered, quit Plymouth | None. Daemon instead polls logind (`ListSessions`) for reuse/switching (`Display.cpp:413–430`, `SeatManager.cpp:149–174`). Env `XDG_SESSION_PATH`/`XDG_SEAT_PATH` point at SDDM's own `org.freedesktop.DisplayManager` objects (`Display.cpp:451–452`) | Registration is needed only so GDM can (a) route reauth to the right session worker, including the temporary-channel fallback when the session cgroup is frozen by systemd-sleep/homed (§19), (b) quit Plymouth, (c) switch-user bookkeeping. For lock compat, no-op `Register*` suffices (Shell tolerates failure). **Compat service.** |
| **PAM authentication (login)** | Worker PAM conversation relayed to greeter via `WorkerManager`↔`UserVerifier` (worker↔daemon synchronous queries, daemon→greeter async signals, `gdm-session.xml`) | Helper PAM conversation relayed to QML greeter over a private Unix socket (`HelperApp::request`, `PamBackend::converse`); mechanisms are whatever the `sddm` PAM stack prompts | Equivalent capability, different transports. SDDM greeter already handles password prompts (and fingerprint only if the `sddm` PAM stack includes it — on this host it does not, see §6). |
| **Unlock authentication** | Shell (via libgdm) → `Manager.OpenReauthenticationChannel(user)` → private D-Bus server (existing session worker, or temporary daemon channel if session cgroup frozen) → `UserVerifier.BeginVerificationForUser("gdm-password", user)` → worker `pam_authenticate`+`pam_acct_mgmt`, **reauth override skips authorization failure** (`gdm-session-worker.c:1512`), **no** `pam_open_session` | **Nothing.** No `org.gnome.DisplayManager`, no verifier, no reauth PAM service | **The core gap.** Fix belongs in a compat component (§7): implement Manager + private channel + UserVerifier backed by PAM workers using unlock-specific PAM services mapped from Shell's wire names. |
| **Session lifecycle** | `GdmSession` state machine around worker jobs; display teardown restarts greeter; timed/autologin; conflicting-session handling (`Greeter.StopConflictingSession`) | `Display` objects per seat/VT; helper exit → `slotHelperFinished` → `Display::stop` → seat jumps to last display or recreates greeter (`Seat.cpp:113–133`) | Compatible for single-seat desktop use. Multi-seat logic exists in both, thinner in SDDM. |
| **Wayland session launching** | Greeter = nested mutter (`gnome-login` session); user session via worker with env built in `gdm-session.c` (`XDG_SESSION_TYPE` at :3000), session registered with logind as class `user` | Greeter compositor configurable (`Wayland.CompositorCommand`, default `weston --shell=kiosk` per sddm.conf docs/man); user session via `/etc/sddm/wayland-session` wrapper → session `Exec` (`Display.cpp:447–479`); env `XDG_SESSION_TYPE/CLASS/VTNR/SEAT` set explicitly | **Works today** (verified on host: GNOME Wayland session via SDDM/Weston). Difference is cosmetic/operational only. |
| **VT management** | VT allocated in worker `set_up_for_new_vt` (`gdm-session-worker.c:2358,2437–2444`, `VT_ACTIVATE` ioctl at :1169) when seat0 has VTs; display↔tty tracked (`display-device`) | Daemon allocates: `fetchAvailableVt`/`setUpNewVt` (`Display.cpp:79–88,119–137`), new VT when greeter and session compositors differ (`:437–442`), `jumpToVt` on stop/reuse | Compatible. Both end with session on its own VT, greeter on another. |
| **logind integration** | Listens seat/session signals; `get_display_and_details_for_bus_sender` maps D-Bus sender → logind session/seat/display (`gdm-manager.c:1261` etc.); detects sleep/homed-frozen session cgroups via cgroup.events (no freezing on lock, §19) | Listens `SeatNew/Removed`, `SecureAttentionKey` (`SeatManager.cpp:118–120,176–194`); queries `ListSessions`/`GetSeat` for reuse, greeter activation, tty-in-use (`Display.cpp:60–88`) | SDDM's logind use is sufficient for launching/switching; it lacks sender→session mapping needed to *validate* reauth callers — compat service must add it (via logind `GetSessionByPID` on sender pid, as GDM does). |
| **User switching** | Shell menu/unlock "Switch User" → `gdm_goto_login_session_sync` → `LocalDisplayFactory.CreateTransientDisplay` (`gdm-common.c:337–367`) → new greeter display on new VT, old session locked+kept running | From greeter: login starts a second `Display` on a new VT while first session keeps running; reuse logic reactivates existing session with logind `UnlockSession`+`ActivateSession` (`Display.cpp:492–495`). From within session: Shell's switch-user calls the GDM factory (absent → fails). SDDM `Seat.SwitchToUser` D-Bus method is a TODO stub, but `Seat.SwitchToGreeter` is implemented (`SeatManager.cpp:149–174`: activates existing `sddm-greeter` logind session or creates a display) | Gap is only the *entry point* from GNOME. Compat service can implement `CreateTransientDisplay` by calling SDDM's `Seat.SwitchToGreeter`. |
| **Screen-lock integration** | Shield created (`canLock` true). **GDM does not freeze anything on lock** (corrected Phase 2.1, §19): `gdm_session_is_frozen` (`gdm-session.c:3356–3385` main / `:3345–3372` in 51.2) only *detects* cgroups frozen by systemd-sleep (`user.slice`) or systemd-homed (`user-<uid>.slice`) and routes reauth to a temporary daemon channel in that case; no freeze setter exists in GDM 51.2, Shell 51.2, or logind | No shield (this audit's bug); SDDM `Session.Lock()`/`Seat.Lock()` are empty TODOs | **Core gap, §2.** Freezing is not part of lock security in either DM (see §19.4 for the documented consequences of omitting it); the gap is the missing `org.gnome.DisplayManager` verifier surface only. |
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
     Shell (it tolerates `UNKNOWN_METHOD`); GDM's bookkeeping serves display/session
     association, Plymouth quit and switch-user routing, not locking (§19).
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
- **Locked-session integrity (corrected Phase 2.1, §19).** GDM does
  **not** freeze the user session on lock — no component does. The only
  freeze setters in the stack are `systemd-sleep` (`user.slice`, on sleep)
  and `systemd-homed` (`user-<uid>.slice`, on home-lock); GDM merely
  *detects* those frozen cgroups (`gdm_session_is_frozen`,
  `gdm-session.c:3356–3385`) to route reauth around the frozen session
  worker. For the compat design: Shell's lock grab (modal `LOCK_SCREEN`
  action mode, clipboard clearing in `screenShield.js:688–692`, input
  redirection to the dialog) is the *entire* lock barrier — exactly as it
  is under GDM for non-homed users. The compat daemon must not freeze the
  session on lock (that would freeze the unlock UI itself); workers live
  in the system cgroup so sleep/homed freezes cannot strand them. The
  security consequences of omitting freeze are documented in §19.4 —
  they are identical to stock GDM normal-lock posture.
- **PAM specifics (corrected Phase 2.1, §22):** unlock must use
  `PAM_DISALLOW_NULL_AUTHTOK` for the password mechanism (mirror
  `gdm-session-worker.c` authenticate, 51.2 `:1388–1392`), must call
  `pam_acct_mgmt` with GDM's reauth semantics (conditional
  `pam_chauthtok(PAM_CHANGE_EXPIRED_AUTHTOK)` on `PAM_NEW_AUTHTOK_REQD`,
  then forced SUCCESS for reauth — replicate deliberately, §22), must
  call `pam_setcred(PAM_REINITIALIZE_CRED)` mirroring GDM's accredit step
  (51.2 worker establish-credentials handler), and must **not** call
  `pam_open_session`/`pam_close_session` (no second logind session),
  ending the handle with `pam_end` on every path. On the Fedora test host
  `password-auth` has `pam_faildelay` (2 s) but **no `pam_faillock` lines**
  **[VERIFIED host]** — the daemon must therefore cap attempts itself
  rather than assuming faillock accounting (§22).
- **Availability / lockout risk.** If the compat daemon dies while a
  session is locked, unlock is impossible until it is restarted from a tty
  (same failure class as a GDM crash at the lock screen). Mitigations:
  worker-per-conversation isolation (PAM module crash kills the worker,
  not the daemon), `Restart=on-failure`, no state held only in memory
  across conversations, and documentation of the tty rescue path.
  Conversely, the logind `UnlockSession` call is **load-bearing, not
  optional** (corrected Phase 2.1, §20): Shell's unlock dialog does not
  deactivate the shield on `VerificationComplete` — deactivation is
  triggered by logind's `Session.Unlock` signal
  (`screenShield.js` `_getLoginSession`), which only the daemon's
  post-success `UnlockSession(captured_id)` call produces, exactly as
  GDM's `session_unlock` does. The daemon must call it only after its
  own PAM worker reports success, with the session id captured at
  channel creation (§21).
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
| Freeze semantics unknown (who sets `cgroup.freeze`, whether compat must) | Medium / Medium | **Resolved Phase 2.1 (§19):** setters are systemd-sleep and systemd-homed only; normal lock never freezes; MVP correctly ships without freeze logic. |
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
   **[Resolved in Phase 2.1 (§19): nobody freezes on lock; setters are
   systemd-sleep/homed only. The question as phrased embeds the false
   premise that a locked session is frozen.]**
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

---

## Phase 2 — Compatibility Architecture Validation (2026-12-16, addendum)

Scope for this phase: validation only. No implementation was written, no
branch/PR was created (work stays on `main`), and no display-manager/PAM/
SELinux/systemd configuration was changed. The runtime observations cited
from the test host pre-date this phase's no-experiment constraint and are
passive (journal/busctl/file timestamps from the Phase 1 boot); no new
authentication or session-switching experiments were performed.
Conclusions are tagged **[VERIFIED]** (direct source or runtime evidence),
**[LIKELY]** (strong inference from verified code), or **[UNVERIFIED]**
(open question). Where Phase 1 left a question unresolved, this section
supersedes it and says so.

### 11. GDM reauthentication — complete sequence [VERIFIED source]

Repository state for this phase: same clones/commits as §3, plus
`gnome-51` branches of gnome-shell (`80f884e`) and gdm (`879cfb0`)
fetched read-only and diff-checked for the lock/reauth logic; divergences
from `main` are flagged where found.

#### 11.1 Sequence for unlocking an existing user session

1. **Shell decides to authenticate.** `UnlockDialog` constructs a libgdm
   `Gdm.Client` (`js/ui/unlockDialog.js`, gnome-51 line 620) and enables
   the `UserVerifierChoiceList`/`UserVerifierCustomJSON` extensions on it.
   `ShellUserVerifier` (`js/gdm/userVerifier.js:349–389`) asks the client
   for a verifier: because a username is known and the prompt is
   `UNLOCK_ONLY` (reauth-only), it calls
   `open_reauthentication_channel(username)` — *not* the system-bus
   verifier. (The system-bus fallback `get_user_verifier()` is taken only
   when there is no username and `reauthOnly` is false, i.e. greeter
   login, `userVerifier.js:359–376`.)
2. **libgdm → Manager.** `GdmClient.open_reauthentication_channel` calls
   `org.gnome.DisplayManager.Manager.OpenReauthenticationChannel(username)`
   on the system bus and, on reply, connects a new GDBusConnection to the
   returned address string and creates a `UserVerifier` proxy at
   `/org/gnome/DisplayManager/Session` (`libgdm/gdm-client.c:37,392–469`;
   extensions are then enabled on that proxy, `:380–390,825–832`).
3. **GDM validates the caller** (`daemon/gdm-manager.c`,
   `gdm_manager_handle_open_reauthentication_channel:1239–1321`):
   `get_display_and_details_for_bus_sender` (`:576–705`) resolves, all from
   **kernel-verified credentials** (system-bus `GetConnectionCredentials`):
   sender pid (`gdm_dbus_get_pid_for_name`), sender uid, logind session id
   for that pid (via the pid's cgroup → session scope; **main-branch
   hardening not in gnome-51:** if the pid is in a systemd *user service*
   rather than a session scope — the comment at `:619–623` names
   gnome-shell explicitly — it falls back to the GDM-managed display
   session for that uid so an unmanaged session on another VT cannot
   hijack reauth; gnome-51 instead uses `gdm_find_display_session(pid, uid)`,
   FETCH_HEAD `gdm-manager.c:472+` **[VERIFIED divergence]**), whether the
   session is a login (greeter) session (`is_login_session`, logind
   session class), the logind session's uid, and it **aborts unless
   caller uid == session uid** (`:660–662`). No resolved
   session/pid/uid → `AccessDenied("No session available")` (`:1263–1270`),
   which Shell treats as fatal in reauth-only mode (no fallback).
4. **Channel routing — two paths:**
   - *Existing user-session worker* (session running and its cgroup not
     frozen, `:1291–1298`): GDM records `session-id-of-caller`, calls
     `gdm_session_start_reauthentication(session, pid, uid)`
     (`gdm-session.c:3401–3426`), which D-Bus-calls
     `StartReauthentication(pid, uid, session_id)` on the *login worker's*
     `org.gnome.DisplayManager.SessionWorker` proxy. That long-lived
     worker process (spawned at login, see §11.2) creates a reauth-mode
     `GdmSession` inside itself, returns its private-server address, and
     the daemon's `on_reauthentication_started_cb` (`gdm-session.c:1067–1097`)
     emits `reauthentication-started(pid, address)`; the manager then
     completes the held `OpenReauthenticationChannel` invocation with that
     address (`gdm-manager.c:2295–2312`, keyed by caller pid in
     `open_reauthentication_requests`).
   - *Temporary channel* (session frozen, §12, `:1300,1310–1319`):
     `open_temporary_reauthentication_channel` creates a fresh reauth-mode
     `GdmSession` **in the daemon** (allowed_user = caller uid, caller
     pid/session-id stored as qdata, `:1134–1211`) and returns its private
     address immediately.
   - Login-screen callers may only reauth for running sessions on a
     compatible display (seat/locality check `are_sessions_compatible`,
     `:1213–1236`, `:1284–1308`) — greeter semantics the compat service
     does not need (it has no GNOME greeter).
5. **Private-bus connection checks.** Every `GdmSession` (login, reauth in
   daemon, or reauth in worker) runs two private GDBusServers created by
   `gdm_dbus_setup_private_server` (`gdm-dbus-util.c:76–114`): directory
   mode `0711`, socket chmod `0666`, random GUID/address — i.e. the
   *address* (returned only to the validated caller) plus handshake-time
   credential checks are the security boundary, not filesystem perms.
   - Outside (client) server: `allow_user_function` (`gdm-session.c:2108–2134`)
     accepts only connections whose peer uid == `allowed_user`; others are
     rejected (`CLIENT_REJECTED`). On accept, `handle_connection_from_outside`
     (`:2033–2068`) exports `UserVerifier` (and `Greeter` only in login
     mode) and emits `CLIENT_CONNECTED` with peer credentials/pid.
   - Worker server: `allow_worker_function` (`:1189–1210`) accepts peer uid
     0 (root workers) or `allowed_user`; the subsequent `Hello` registration
     (`register_worker`, `:1228–1342`) additionally requires the connection
     to be in the tracked pending list and binds it to the conversation
     whose `worker_pid` matches the peer pid.
   - Transient-channel bookkeeping keyed by caller pid
     (`gdm-manager.c:1036–1082`): a rejected client whose pid is not the
     channel owner (and not even in the same logind session) is ignored;
     otherwise the transient session is closed. Disconnect/cancel likewise
     close it.
6. **Verification conversation.** Shell's `AuthServices._startService`
   (`js/gdm/authServices.js:449–473`) calls
   `BeginVerificationForUser(service_name, username)` (or
   `BeginVerification` without a user) on the private-bus verifier, for
   each enabled mechanism in parallel. Daemon-side
   (`gdm_session_handle_client_begin_verification_for_user`,
   `gdm-session.c:1680–1696` → `begin_verification_conversation:1484–1516`):
   service allowlist first — name must start with `gdm-`, contain no `/`,
   and not be a daemon-only service (`gdm-autologin`,
   `gdm-direct-login`(?), launch-environment; list at
   `gdm-session.c:1454–1482` **[VERIFIED prefix+denylist mechanism]**) —
   then a worker job is spawned (`gdm_session_start_conversation` →
   `GdmSessionWorkerJob`): `execve(LIBEXECDIR/gdm-session-worker)` with
   argv[0] as a human-readable job title `gdm-session-worker [pam/<svc>]`,
   env `GDM_SESSION_DBUS_ADDRESS=<worker-server address>` and
   `GDM_SESSION_FOR_REAUTH=1` for reauth jobs, `PR_SET_PDEATHSIG=SIGTERM`
   in the child (`gdm-session-worker-job.c:224–294`, esp. `:236–240,269–279`;
   child setup `:120–135`). The worker connects to the daemon's worker
   server, sends `Hello`, and only then does the daemon emit
   `ConversationStarted(service)` to the client and call
   `setup_for_user/service+username` on the worker
   (`register_worker`, `gdm-session.c:1320–1338`).
   **Username association [VERIFIED]**: the username string from
   `BeginVerificationForUser` is stored (`starting_username`, `:1692`) and
   passed to `gdm_session_setup_for_user` (`:2703–2723`); *no check that
   its uid equals `allowed_user` exists in the inspected handlers* (main
   branch). The binding that actually occurs is indirect: channel access
   is uid-gated (§11.1.5) and the channel was created for that uid's
   session (§11.1.3). A deliberate compat hardening ( §14, T1) is to add
   the missing uid==username check.
7. **PAM relay.** Worker state machine: `setup → authenticate → authorize`
   (`gdm-session-worker.c:2897–2922`). `pam_authenticate` with
   `PAM_DISALLOW_NULL_AUTHTOK` when a password is required (`:1409–1414`);
   error mapping collapses unknown-user to auth-error (`:1448–1456`).
   The PAM conversation callback blocks in synchronous WorkerManager
   D-Bus calls to the daemon (`gdm_session_worker_ask_for_secret` →
   `SecretInfoQuery` sync call, `:493–520`; info/problem likewise,
   choice-list/CustomJSON only if the PAM module requests those
   extensions). Daemon handlers (`gdm-session.c:877–947`) stash the
   worker invocation as the conversation's `pending_invocation` and
   re-emit it as a `UserVerifier` **signal** (`SecretInfoQuery`/
   `InfoQuery`/`ChoiceQuery`/`Request`) to the client without completing
   the worker call. Shell shows the prompt; its answer returns via
   `UserVerifier.AnswerQuery` → `gdm_session_answer_query`
   (`gdm-session.c:3277–3292`) completing the held worker invocation with
   the answer string. `pam_acct_mgmt` follows (`:1492`); for reauth
   sessions the authorization result is then forced to success
   (`:1512–1514`) because the user is already logged in. **No**
   `pam_open_session`/`pam_setcred` session establishment happens in
   reauth mode (`pam_open_session` at `:2453` belongs to the login flow).
8. **Completion / failure signalling.**
   - Success: worker reaches AUTHORIZED → daemon emits
     `VerificationComplete(service)` to the client (Shell deactivates the
     shield itself) *and*, for the existing-session path, the hosting
     worker emits `Reauthenticated(service, caller_pid)` to the daemon
     (`gdm-session-worker.c:3204–3220` → `gdm-session.c:1099–1108`
     `worker_on_reauthenticated`), upon which the manager calls
     `switch_to_compatible_user_session` (`gdm-manager.c:714–768`):
     activate the user session's VT via logind and call logind
     `UnlockSession(session_id)` (`session_unlock`, `:321–351`). For the
     temporary/frozen path the manager's
     `on_reauthentication_verification_complete` (`:1102–1126`) does the
     equivalent (`session_unlock` for unmanaged sessions, VT-switch for
     frozen managed ones) and closes the transient session.
   - Failure: worker errors are mapped to
     `VerificationFailed(service)` / `ServiceUnavailable(service,msg)`
     signals (e.g. `PAM_AUTHINFO_UNAVAIL`/`PAM_MODULE_UNKNOWN` →
     service-unavailable at `gdm-session-worker.c:1416–1433`; Shell marks
     the mechanism unavailable and continues with others,
     `authServices.js:459–465`); `ConversationStopped` follows; Shell's
     failed-attempt counter/allowed-failures logic decides retry vs reset
     (`authServices.js:400–417`). `Cancel` (no args) stops all
     conversations for the client (`gdm_session_cancel` →
     `CANCELLED` signal chain) and kills workers via `SIGTERM`
     (`gdm-session-worker-job.c:352–375` area).

#### 11.2 Minimum GDM-compatible functionality for unlocking

| Surface | Needed for unlock? | Evidence |
|---|---|---|
| `Manager.Version` ≥ 3.5.91 | **Yes — gate** | `loginManager.js:38–54` |
| `Manager.RegisterSession/RegisterDisplay` | No-op OK (Shell tolerates failure) | `loginManager.js:56–92`; handlers `gdm-manager.c:838–932` |
| `Manager.OpenReauthenticationChannel` + private GDBusServer + credential checks | **Yes** | §11.1.2–5 |
| `UserVerifier` methods+signals ( password mechanism ) | **Yes** | §11.1.6–8; XML `gdm-session.xml` |
| `UserVerifier.EnableExtensions` accepting ChoiceList/CustomJSON names | **Yes (accept-and-ignore OK)** — libgdm calls it whenever Shell enabled extensions; failure to *export* those optional interfaces is tolerated at proxy creation (`gdm-client.c:825–864`) but the EnableExtensions call itself must not error the verifier creation path **[LIKELY]** | `gdm-session.c:1629–1660` |
| PAM worker per conversation (auth+acct, no session) | **Yes** | §11.1.7 |
| ChoiceList / CustomJSON mechanisms | No (only for SSSD/enterprise PAM modules that request them; password/fingerprint prompts use SecretInfoQuery) | `gdm-session.c:786–875` returns `NOT_SUPPORTED` if client didn't enable them |
| Smartcard mechanism | Optional (Shell degrades to ServiceUnavailable) | `authServicesLegacy.js:38–43` |
| `Manager.OpenSession`, `Greeter` interface, system-bus verifier | No — greeter-login only; unlock uses the private channel | `userVerifier.js:349–389` |
| `LocalDisplayFactory.CreateTransientDisplay` | No for lock/unlock; **yes for switch-user menu parity** | `gdm-common.c:337–367` |

**Independent implementation without copying substantial GDM code
[LIKELY]:** the wire protocol is fully specified by the interface XMLs
(`gdm-manager.xml`, `gdm-session.xml`, `gdm-session-worker.xml` — the
latter is *internal* GDM worker↔daemon and need not be reproduced; a
compat daemon can relay PAM prompts over a private socketpair to its
workers instead). The irreducible reimplementation is: sender→session
resolution (§11.1.3), private-server lifecycle + credential checks
(§11.1.5), conversation state machine with pending-query relay
(§11.1.7), and the PAM worker core (~150 lines of `pam_start/
authenticate/acct_mgmt` + conversation callback). That is a clean-room
implementation against published interface XMLs (functional spec), not a
port of GDM's session/display management. Licensing note: GDM/SDDM/Shell
are GPL-2.0; shipping the compat daemon under GPL-2.0 (as this repo does)
avoids any copy-vs-reimplement legal question for the interface
definitions. **[LIKELY]** effort unchanged from §10 for the MVP.

### 12. Session freezing and locking [VERIFIED source]

**Answer in one line: normal screen lock involves no freezing by Shell,
GDM, or logind. Freezing exists only for sleep transitions and homed
locks, and is neither necessary nor sufficient for basic locking.**

#### 12.1 Who freezes, and when

- **Sleep:** `systemd-sleep` (`src/sleep/sleep.c:630–690` in systemd main)
  freezes `user.slice` (`SPECIAL_USER_SLICE`, `src/basic/special.h:119`)
  before *every* sleep operation and thaws after, via the
  `UnitFreezer` helper (`src/shared/bus-unit-util.c:3304–3386`, calling
  `org.freedesktop.systemd1.Manager.FreezeUnit/ThawUnit`, implemented by
  `Unit.Freeze/Thaw` in `src/core/dbus-unit.c:1105+` behind polkit
  manage-units + SELinux unit-access checks). Opt-out:
  `SYSTEMD_SLEEP_FREEZE_USER_SESSIONS=0`. Merged in systemd PR #30612
  (Mar 2024, v256) **[VERIFIED source + PR record]**.
- **Homed lock:** `systemd-homed` (`src/home/homework.c:1901–2004`)
  freezes `user-<uid>.slice` before suspending the user's LUKS volume on
  home-lock and thaws after successful unlock-resume, via the same
  UnitFreezer helper. Opt-out: `SYSTEMD_HOME_LOCK_FREEZE_SESSION=0`.
  Rationale (commit message): prevent a half-frozen session (compositor
  alive, home-touching threads hung in dm-crypt) from killing apps.
- **Normal GNOME lock: nobody freezes anything.** Grep-verified absence
  of any Freeze/FreezeUnit call in gnome-shell (JS+C), GDM daemon/common/
  libgdm, and gnome-session. Shell *cannot* be frozen while locked — it
  hosts the unlock dialog and must answer PAM prompts. Logind's
  `SetLockedHint` (`logind-session-dbus.c:334–364`, `logind-session.c:1254–1268`)
  only records a boolean hint; logind does not freeze on lock/unlock
  signals (`session_send_lock`, `logind-session-dbus.c:893–928`, emits
  signals only).

#### 12.2 Why GDM checks `is_frozen` at all

`gdm_session_is_frozen` (`gdm-session.c:3356–3385`) reads
`cgroup.events` of the session leader's cgroup. It is true exactly in the
two cases above (sleep freeze of `user.slice`, homed freeze of
`user-<uid>.slice` — the session cgroup is a descendant of both). In
those states the long-lived session worker cannot run, so
`OpenReauthenticationChannel` falls back to a **temporary channel in the
daemon** (§11.1.4). It is a routing concern for reauth, not a locking
mechanism. **[VERIFIED source]**

#### 12.3 Does SDDM's lifecycle differ here?

No. Sleep/homed freezing acts on `user.slice`/`user-<uid>.slice`
regardless of which DM launched the session; SDDM-launched GNOME sessions
are frozen/thawed by systemd-sleep/homed identically. SDDM itself neither
freezes nor thaws (no FreezeUnit calls in its tree — grep-verified
Phase 1 and re-verified Phase 2.1 **[VERIFIED]**).

#### 12.4 Necessity judgement

- **Basic locking (this project's goal): freezing is not necessary and
  must not be applied to the session** (it would freeze the unlock UI).
  The authenticator barrier is mutter's modal grab + Shell's locked
  session mode + PAM reauth. **[VERIFIED by code path necessity]**
- **Security/power behaviour:** freezing matters for (a) sleep
  consistency (already handled by systemd-sleep for every DM), and
  (b) homed "secure lock" (LUKS key eviction), where homed freezes the
  whole user slice so no session process can touch the suspended home.
  A future GNOME "secure lock" design (GDM shield in a separate session)
  is documented only as research notes (pad.gnome.org "Secure Lock"
  research, 2024) — **[UNVERIFIED as shipped behaviour]**; no such
  freezing exists in the inspected gnome-51/main code.
- **Compat implication:** design workers to live in the *system* cgroup
  (daemon children), never in `user.slice`, and always use the
  temporary-channel style. Then sleep/homed freezes cannot strand the
  authenticator, and no freeze/thaw logic is needed in the MVP.
  Controlling VT switching is likewise unaffected: a locked session's
  processes keep running (media, downloads) by design; switching to a
  tty requires a fresh tty password login — freeze would not change that
  either. **[VERIFIED reasoning from code paths above]**

### 13. SDDM integration opportunities [VERIFIED source]

Reusable as-is (no SDDM patch needed for lock MVP):

- **`Seat.SwitchToGreeter`** (`DisplayManager.cpp:151–153` →
  `SeatManager::switchToGreeter`, `SeatManager.cpp:149–174`): finds the
  existing `sddm-greeter` logind session via `ListSessions` and
  `Activate()`s it, else creates a new greeter display. This is the exact
  primitive compat's `CreateTransientDisplay` should call for switch-user.
  (SDDM's `Seat.SwitchToUser`/`SwitchToGuest`/`Lock` D-Bus methods are
  TODO stubs, `DisplayManager.cpp:155–165` — compat must not depend on
  them; `SwitchToGreeter` suffices.)
- **logind session discovery patterns** for sender validation:
  `Display::startAuth` reuse scan (`Display.cpp:413–430`, logind
  `ListSessions` + per-session `Service()`/`State()`), greeter-session
  activation scan (`SeatManager.cpp:155–169`), tty-in-use check
  (`Display.cpp:60–88`). Compat can query logind directly the same way;
  no SDDM-internal state needs exposing.
- **PAM helper pattern** as the template for compat workers:
  `PamBackend::start` service selection (`PamBackend.cpp:217–232`),
  `authenticate` = `pam_authenticate`+`pam_acct_mgmt` (`:234–244`),
  conversation relay to the (here: daemon) front-end
  (`PamBackend::converse`, `:298+`; `HelperApp::request`,
  `HelperApp.cpp:214–227`), root helper that `setuid`s only for session
  exec (`UserSession.cpp:341–342`) and closes the PAM session on exit
  (`HelperApp.cpp:284–292`). The *protocol* (greeter socket messages) is
  not reusable for the D-Bus verifier, but the process/privilege shape is
  the right template. **[LIKELY]**
- **Session/VT lifecycle parity** (no action needed):
  env construction incl. `XDG_SESSION_CLASS=user`, `XDG_SESSION_TYPE`
  from the `.desktop` file, `XDG_VTNR` (`Display.cpp:447–463`);
  `pam_systemd` session creation identical to GDM's; greeter stop 5 s
  after session start (`Display.cpp:562–567`); helper-finish →
  `Display::stop` → seat VT jump/new greeter (`Display.cpp:306–329,541–549`,
  `Seat.cpp:113–133`); multi-display reuse with logind
  `UnlockSession`+`ActivateSession` (`Display.cpp:492–495`).
- **Wayland greeter launching** (`Greeter.cpp:231–236` auth with
  display-server command; `WaylandDisplayServer`, config
  `Wayland.CompositorCommand` default `weston --shell=kiosk`): untouched
  by compat; the compat daemon must simply not assume the greeter is
  GNOME-based.

Not reusable / not to duplicate: SDDM's greeter socket protocol and QML
auth UI (compat talks to Shell, not the greeter); SDDM's AccountsService
absence (compat needs logind + `getpwnam` only); SDDM's `Session.Lock`
TODO stubs (compat must not call them — they are no-ops).

### 14. Security threat model for `sddm-gnome-compat`

**Assets:** locked sessions' confidentiality/integrity; user passwords &
PAM tokens in transit; integrity of logind `LockedHint`/unlock signalling;
availability of the unlock path itself.
**Actors:** (A1) physical attacker at the locked screen; (A2) malicious
process running as another local user; (A3) malicious process running as
the *same* user inside the session; (A4) malicious/compromised session
client claiming another user's channel (subset of A2/A3); (A5) network
attacker — out of scope (no network surface by design).
**Trust boundaries:** system bus (name ownership), private reauth bus
(socket + GUID + credential checks), daemon↔worker socketpair, worker↔PAM.

| # | Threat | Mitigation (design) | GDM precedent |
|---|---|---|---|
| T1 | Cross-user unlock attempt: call `OpenReauthenticationChannel(victim)` or `BeginVerificationForUser(victim)` | Kernel credentials only: peer uid (system bus `GetConnectionCredentials`) must equal `getpwnam(username).uid`; sender pid's logind session (by cgroup via `GetSessionByPID`) must be that user's graphical session; **also bind `BeginVerificationForUser` username uid == channel uid** (stricter than GDM, which does not check this in inspected handlers — prevents faillock probing of other accounts) **[VERIFIED GDM gap, main branch]** | uid==session-uid check `gdm-manager.c:660–662`; uid-only private-bus auth `gdm-session.c:2108–2134` |
| T2 | Same-uid process races the real Shell to the private bus / learns channel address | Address returned only on the validated caller's invocation reply; socket dir `0711` + random socket name + GUID (mirror `gdm_dbus_setup_private_server`, `gdm-dbus-util.c:76–114`); accept **first connection only**, and require peer **pid == pid captured at channel creation** (stricter than GDM's uid-only outside auth — deliberate) **[design]**; reject+close channel on mismatched pid (cf. manager rejected-client logic `gdm-manager.c:1036–1074`) | uid-only accept **[VERIFIED]**; pid binding is compat hardening **[LIKELY necessary]** |
| T3 | Fake lock prompt harvesting the password | Signals only emitted on the validated channel connection; worker prompts originate from PAM itself; daemon never logs answers | Same model in GDM |
| T4 | Service-name manipulation (`BeginVerification("../../etc/shadow")`-style, daemon-only services) | Fixed allowlist map from wire names (`gdm-password`, `gdm-fingerprint`) to compat-owned PAM services; reject `/`, unknown, and daemon-only names — mirror `is_client_allowed_service` (`gdm-session.c:1461–1482`) **[VERIFIED]** | Same |
| T5 | Password guessing / faillock abuse against own account via stolen channel | PAM stack's own `pam_faillock`/`pam_faildelay` (Fedora `password-auth`); daemon caps failed verifications per channel (e.g. close after N or Shell's allowed-failures), worker wall-clock timeouts, channel idle timeout; Shell client-side counters are *not* trusted | GDM relies on PAM + Shell counters **[VERIFIED]** |
| T6 | Worker compromise / PAM module crash | Fork per conversation, no listening sockets in worker, `PR_SET_PDEATHSIG` (mirror `gdm-session-worker-job.c` child setup), kill on cancel/disconnect, daemon survives worker death (conversation → `VerificationFailed`), rlimits (`RLIMIT_NPROC`/`CORE=0`) | GDM job model **[VERIFIED]** |
| T7 | Daemon crash while a session is locked → permanent lockout | `Restart=on-failure`; workers independent of daemon state after fork except relay (crash mid-conversation fails that attempt, screen stays locked, tty rescue documented); no in-memory-only unlock state | Same class as GDM crash **[VERIFIED behaviour class]** |
| T8 | PID/session reuse races (validate → connect gap) | Capture `pidfd` for sender pid at validation; re-verify at private-bus accept via peer credentials (kernel pid at connect time) and re-check the logind session id is still owned by uid; bind channel struct to captured {pidfd, uid, logind session id, username} and re-check on every method | GDM keys transient sessions by caller pid (`gdm-manager.c:1175–1177,1259–1261`) **[VERIFIED]** |
| T9 | Unauthorized unlock *signalling* (forcing logind Unlock without auth) | Daemon calls logind `UnlockSession(captured_id)` **only** after `VerificationComplete` from its own PAM worker; never expose a general unlock method; channel is single-use (close after success) | GDM `session_unlock` only from reauth completion paths **[VERIFIED]** |
| T10 | DoS: channel/worker/socket exhaustion by local users | Per-uid + global caps on channels and workers; rate limit `OpenReauthenticationChannel`; stale-socket cleanup at startup; workers time-boxed | GDM bounds by session existence; compat adds explicit caps **[design]** |
| T11 | SELinux confinement bypass / socket labelling | Run daemon+workers in existing `xdm_t` (Fedora: `sddm`/`sddm-helper` already run there and successfully do PAM **[VERIFIED host]**, so PAM/shadow/logind access is proven in-domain); ship file contexts for binary (`xdm_exec_t`) and `/run/sddm-gnome-compat/**`; workers are fork+exec of same binary (no new transition). Confined-user spins still need VM testing **[UNVERIFIED]** | GDM workers run `xdm_t` on Fedora **[LIKELY from packaging]** |
| T12 | Token leakage via logs/core dumps | Never log answers/prompts beyond service+result; `explicit_bzero` answer/response buffers after use; worker `RLIMIT_CORE=0`; daemon `Dumpable=0`, `ProtectControlGroups` etc. in unit (noting PAM needs `CAP_DAC_OVERRIDE` etc. — bounding set must be tested, not guessed) | GDM worker discipline **[LIKELY]** |

**Privilege posture:** daemon and workers run as root (unavoidable for
`pam_unix` shadow access and for owning the system-bus name under
`gdm.conf`-style policy; privilege *separation* is achieved by the
fork-per-conversation worker that never talks to Shell directly, exactly
as GDM and `sddm-helper` do). No new setuid binaries. The service exposes
**no** general authentication API: the only PAM transactions it will ever
start are reauth verifications bound to {validated sender pid/uid,
captured logind session, channel uid == PAM username}, for unlocking that
one session. **[design requirement]**

### 15. Runtime verification plan (design only — not executed in this phase)

All tests in a Fedora VM (snapshot before/after each DM switch), first
establishing a **GDM golden baseline** on the identical install, then
SDDM, then SDDM+compat. Artifacts per test: `journalctl -b -u display-manager
-u sddm-gnome-compat -u gdm --user -u gsd-media-keys`, `busctl` introspection
dumps, `loginctl show-session <id> -p LockedHint -p State -p Type`,
`ausearch -m avc` (SELinux), VM console screenshots. A D-Bus monitor trace
(`busctl monitor`) of the GDM unlock flow is captured once as the golden
reference for protocol comparison. **[plan]**

| # | Test | Key assertions (compat must match GDM unless noted) |
|---|---|---|
| 1 | Boot → SDDM greeter → login | Custom QML theme unchanged; GNOME Wayland session; oo7/keyring unlocked; **no** "Screen Lock disabled" notification; `lock-warning-shown` absent |
| 2 | `Super+L` under SDDM+compat | Screen locks (shield shown); `org.gnome.ScreenSaver.GetActive` true; `LockedHint=true`; journal shows no ServiceUnknown/lock errors |
| 3 | Correct password unlock | Desktop restored; `LockedHint=false`; logind `Unlock` broadcast observed; clipboard contents cleared by lock |
| 4 | Incorrect password ×3, then correct | Failures counted by PAM (`pam_faillock` state consistent with GDM baseline); no unlock; correct password still works afterwards |
| 5 | Idle auto-lock | With `lock-delay` set: blank → lock after delay; wake requires auth |
| 6 | Suspend → resume | Never unlocked-and-live at resume: shield present after resume, correct password required; `PrepareForSleep` handling matches baseline (incl. `user.slice` freeze/thaw not stranding compat workers) |
| 7 | Multiple users | Second user logs in on new VT (greeter `SwitchToGreeter` path); both sessions listed in logind; each locks/unlocks independently; cross-user `OpenReauthenticationChannel` denied (log evidence) |
| 8 | User switching | From session menu *and* from unlock dialog ("Switch User…"): greeter appears, first session locked/not terminated; back-switch unlocks via reauth |
| 9 | VT switching while locked | Ctrl+Alt+F3 tty login works; locked desktop not reachable unlocked; switching back shows shield; external locker attempts (`swaylock` etc.) documented as unsupported-by-mutter (expected) |
| 10 | Logout/termination | Logout from locked/unlocked; session targets cleaned; greeter restarts; channels for dead sessions closed (no stale sockets/workers in `ps`) |
| 11 | Repeated cycles | 20× lock/unlock loop: no leaked workers/sockets/fds (daemon `systemctl show` + `ls /run/sddm-gnome-compat`), no journal errors |
| 12 | Service restart/failure | `systemctl restart sddm-gnome-compat` while unlocked (transparent), while locked (documented rescue: unlock still possible after restart **or** tty recovery per §14 T7 — expected behaviour must be *defined and verified*, not assumed), `kill -9` a worker mid-prompt (clean failure, retry works), name-conflict boot with `gdm.service` also enabled (compat refuses cleanly) |

Negative security tests (subset of §14, VM only): other-uid
`OpenReauthenticationChannel` denial; same-uid non-shell process racing
the private bus (pid binding); `BeginVerificationForUser` with another
username (denied by compat binding); bogus service names
(`../../etc/passwd`, `gdm-autologin`) denied; channel spam rate-limit;
worker `kill -9` mid-conversation.

### 16. Architecture decision (A vs B vs C)

- **A. Extend SDDM directly** (daemon claims `org.gnome.DisplayManager`,
  verifier+PAM broker in daemon/helper). Best long-term cohesion and zero
  new SELinux contexts on Fedora, and reuses SDDM's session map for
  validation. Costs: QtDBus private-server (`QDBusServer`) maturity is
  **[UNVERIFIED]**; blocking PAM must be isolated into helper/worker
  processes anyway (so the "in-daemon" saving is mostly packaging);
  GNOME-specific code in a KDE-governed upstream; Fedora carries a fork
  delta on every SDDM update. Maintainability: medium-high once upstreamed,
  high until then.
- **B. Separate `sddm-gnome-compat` service only.** Costs: one more root
  daemon + Fedora SELinux packaging. Benefits: GDBusServer/codegen exactly
  match libgdm's expectations (§11); fully additive/rollback-safe;
  testable in isolation; useful with any DM; zero risk to SDDM's greeter/
  session code paths. Security posture is *equivalent* to A if the same
  worker discipline is used (privilege lives in the worker either way).
- **C. Small SDDM patch + separate service.** The only SDDM-side items
  that could plausibly help are: (i) implementing `Seat.SwitchToUser`
  (unnecessary — `SwitchToGreeter` already serves switch-user via the
  compat factory call), (ii) exposing SDDM's display↔logind-session map
  (unnecessary — compat queries logind directly, §13), (iii) claiming the
  D-Bus name in-daemon and proxying to the service (adds a hop and a
  failure mode for no security gain). Every candidate patch duplicates
  what logind already answers. **C's patch component is therefore
  **[LIKELY]** unnecessary complexity**; revisit only if Phase-2 runtime
  tests (§15) reveal a validation need logind cannot satisfy.

**Recommendation: B** (separate service only), with A as the explicit
long-term upstreaming path once B is proven. This matches the Phase 1
recommendation, now with the reauth/freeze evidence filled in.

### 17. Final recommended architecture (summary)

`sddm-gnome-compat` (C/GLib, root, `Type=dbus`, `Conflicts=gdm.service`):

1. System bus: owns `org.gnome.DisplayManager` (own policy file, root-only
   ownership, narrow default-allow list §14). `Manager` object:
   `Version="3.6.0"`, `RegisterSession/RegisterDisplay` no-op-success,
   `OpenReauthenticationChannel` (sender validation per §14 T1/T8 →
   always-temporary private `GDBusServer` in `/run/sddm-gnome-compat/`
   (0711 dir, socket 0666, random GUID — mirroring
   `gdm_dbus_setup_private_server`), first-connection + pid/uid binding),
   `OpenSession` → `AccessDenied` stub.
2. Private bus: `UserVerifier` at `/org/gnome/DisplayManager/Session`
   (password mechanism MVP; fingerprint phase 2), service allowlist +
   username-uid binding, conversations in forked PAM workers over a
   socketpair (prompts relayed as signals, answers via held
   `AnswerQuery`), `pam_authenticate`+`pam_acct_mgmt` (+conditional
   `pam_chauthtok`, `pam_setcred(PAM_REINITIALIZE_CRED)`), never
   `pam_open_session` (§22).
3. On `VerificationComplete`: emit signal to client, call logind
   `UnlockSession(captured_session_id)` (root caller), close channel,
   reap worker. On cancel/disconnect/failure-limit: `VerificationFailed`/
   `ConversationStopped`, close channel, reap worker.
4. `LocalDisplayFactory.CreateTransientDisplay`: validate sender, call
   SDDM `Seat.SwitchToGreeter`, return dummy object path.
5. No freezing logic; workers are system-cgroup children (freeze-safe
   per §12). No changes to SDDM, Shell, gnome-session, logind, or PAM
   stacks beyond *adding* compat-owned PAM service files.
6. Fedora packaging: spec + unit + D-Bus policy + PAM files +
   SELinux file contexts (`xdm_exec_t` for binaries, runtime dir labels),
   `Conflicts=gdm.service` in unit, config for enabled mechanisms.

### 18. Remaining uncertainties (updated)

- **Resolved in Phase 2:** who freezes sessions (§12: `systemd-sleep`
  and `systemd-homed` only; normal lock never freezes), complete GDM
  reauth sequence (§11), minimum interface set (§11.2), SDDM reuse points
  (§13).
- **[UNVERIFIED]** Exact logind `Session.State` values while locked and
  `GetSessionByPID` behaviour for shell pids under `user@` services —
  to be captured in the §15 VM baseline (GDM) before finalising sender
  validation rules; main-branch GDM already contains a fallback for the
  "shell not in session scope" case (`gdm-manager.c:618–632`) which compat
  should mirror, while gnome-51 uses `gdm_find_display_session` instead.
- **[UNVERIFIED]** Whether any Shell unlock-adjacent flow (Settings
  reauthentication via polkit, smartcard insertion, fingerprint
  pre-emptive input) ever touches system-bus verifier/`OpenSession` from
  a user session — source says no for unlock; confirm with the golden
  D-Bus trace in §15 test 1–3.
- **[UNVERIFIED]** Physical `Super+L` observation on the current host
  under SDDM (still not performed; source + passive runtime evidence
  remain conclusive, §2).
- **[UNVERIFIED]** Qt `QDBusServer` suitability (only affects a future
  Option A), confined-user SELinux behaviour, and fingerprint PAM prompt
  quirks with `pam_fprintd` under a root worker.
- **[UNVERIFIED]** Upstream appetite (SDDM/GNOME/systemd) for any of this;
  the separate-daemon design deliberately minimises that dependency.

---

## Phase 2.1 — Resolve Architecture Blockers (2026-12-16, addendum)

Scope: validation only, on `main`, no implementation, no branches/PRs, no
changes to SDDM/GNOME Shell/PAM/systemd/SELinux configuration, and no new
authentication or session-switching experiments. New evidence gathered for
this phase: GDM and GNOME Shell **51.2 tags** (the Fedora 45 builds;
`gdm 51.2` peeled `601a951`, `gnome-shell 51.2` peeled `c3d4803`), strings
inspection of the installed Fedora binaries, the installed libgdm typelib
(via the non-privileged probe in §23.3), and the host's authselect PAM
files. Conflicting Phase 1/2 statements identified by review have been
corrected **in place** (§§2.3, 4, 5, 8, 10, 12.3–12.4, 17); this chapter is
the corrected, consolidated account. Tags: **[VERIFIED]** source/runtime,
**[LIKELY]** inference, **[UNVERIFIED]** open.

### 19. Corrected session-freezing analysis

**Verdict: normal GNOME locking never freezes any cgroup — not by Shell,
not by GDM, not by logind. The Phase 1 claim "GDM additionally freezes
the user session cgroup while locked" was wrong and has been corrected
in place (§§2.3, 4, 8, 10). [VERIFIED]**

#### 19.1 Who writes `cgroup.freeze` (Fedora 45 / GDM 51.2 trace)

- **GDM 51.2 tree:** the *only* freeze-related code in
  `daemon/gdm-manager.c`, `daemon/gdm-session.c`,
  `daemon/gdm-session-worker.c`, `common/gdm-common.c`,
  `libgdm/gdm-client.c` (tag `51.2`, grep `freeze|frozen`) is the
  **reader**: `gdm_session_is_frozen` (`gdm-session.c:3345–3372` in 51.2)
  reads `cgroup.events` of the session leader's cgroup, and its two call
  sites in the manager (`gdm-manager.c:1175` check, `:1183` debug, plus
  `:999` debug string). No `FreezeUnit`, no `cgroup.freeze` write, no
  thaw call anywhere in those files. **[VERIFIED]**
- **GNOME Shell 51.2 tree:** `git grep FreezeUnit` over the whole tag —
  zero hits; `screenShield.js` has no freeze reference. Strings in the
  installed `/usr/bin/gnome-shell` binary: no `FreezeUnit`, no
  `cgroup.freeze`. Same for installed `/usr/bin/gdm` and
  `/usr/libexec/gdm-session-worker`. **[VERIFIED host]**
- **systemd (the only writers):**
  - `systemd-sleep` freezes **`user.slice`** around every sleep
    operation (`src/sleep/sleep.c:643–687`, `SPECIAL_USER_SLICE` =
    `"user.slice"`, `src/basic/special.h:119`), via `UnitFreezer`
    (`src/shared/bus-unit-util.c:3349–3386`: `FreezeUnit`/`ThawUnit` on
    `org.freedesktop.systemd1.Manager`, implemented by `Unit.Freeze/Thaw`
    in `src/core/dbus-unit.c:1105+` behind polkit manage-units + SELinux
    unit-access checks). Opt-out env `SYSTEMD_SLEEP_FREEZE_USER_SESSIONS=0`.
    Merged via systemd PR #30612 (2024-03-06, v256). **[VERIFIED source]**
  - `systemd-homed` freezes **`user-<uid>.slice`** before LUKS-suspending
    a locked home and thaws after successful unlock-resume
    (`src/home/homework.c:1901–2004`, same UnitFreezer helper; opt-out
    `SYSTEMD_HOME_LOCK_FREEZE_SESSION=0`). **[VERIFIED source]**
  - Fedora 262.2 build evidence: `FreezeUnit`/`ThawUnit` strings present
    in `/usr/lib64/systemd/libsystemd-shared-262.2-1.fc45.so`,
    `SYSTEMD_SLEEP_FREEZE_USER_SESSIONS` in
    `/usr/lib/systemd/systemd-sleep`, `FreezeUnit` method in installed
    `/usr/share/dbus-1/interfaces/org.freedesktop.systemd1.Manager.xml:591`;
    **no** FreezeUnit/cgroup.freeze strings in `systemd-logind` or the
    PID 1 binary. **[VERIFIED host]**
  - Host runtime corroboration (unlocked state): `user.slice`,
    `user-1000.slice` and `session-2.scope` all show `cgroup.freeze=0`,
    session `cgroup.events frozen 0`. **[VERIFIED host]**

#### 19.2 Which cgroup, and is Shell responsive?

- Normal lock: **no cgroup is frozen; Shell remains fully responsive** —
  it must, to host the unlock dialog and answer PAM prompts. [VERIFIED]
- Sleep: `user.slice` (all user sessions/services) frozen only for the
  duration of the sleep transition by systemd-sleep. [VERIFIED]
- Homed lock: `user-<uid>.slice` (that user's sessions/services) frozen
  for the duration of the LUKS-suspended home. Shell in that session is
  frozen too — which is precisely why future "secure lock" designs
  (research notes only, §12.4) contemplate moving the shield into a
  separate GDM session. No such behaviour exists in Fedora's 51.2 stack.
  [VERIFIED source; future design UNVERIFIED/not shipped]

#### 19.3 Relation to lock state

The freeze is tied to **sleep** and **homed-lock** lifecycles, never to
the logind lock state. GDM's `is_frozen` check exists solely to route
reauthentication around a session worker that cannot run because its
cgroup is frozen by one of those two actors (temporary daemon channel
fallback, §11.1.4). Any `$SYSTEMD_HOME_SUSPEND`-style homed integration
is a separate, future feature (see the GNOME "Secure Lock" research pad,
2024 — a design document, not shipped behaviour). **[VERIFIED]**

#### 19.4 Must the compat service reproduce freezing? Security consequences of omitting it

**No. [VERIFIED]** Omitting freeze logic in `sddm-gnome-compat` gives
posture *identical to stock GDM normal lock* for non-homed users:

- Locked-session processes keep running (media, downloads, timers) —
  stock GNOME semantics under GDM today. The auth barrier is mutter's
  modal grab + Shell's locked session mode + PAM reauth, not process
  suspension. An attacker who switches to a tty still faces a full PAM
  login at getty; freezing would not change VT semantics either way.
- Sleep and homed freezes continue to happen DM-independently
  (systemd-sleep/homed act on `user.slice` / `user-<uid>.slice` no
  matter who launched the session), and compat workers — children of a
  system service, never in `user.slice` — remain able to service reauth
  in exactly the states where GDM switches to its temporary channel.
- **Explicit non-goal / limitation:** homed "secure lock" (LUKS key
  eviction with the session frozen and a separate shield) is **not**
  replicated and must not be claimed. For homed-backed users the compat
  PAM stacks (§22) include whatever `pam_systemd_home` behaviour the
  distro's `password-auth` provides; whether reauth against a
  homed-locked home works at all is **[UNVERIFIED]** and is a VM test
  gate (§25), not an MVP support claim. On the test host `password-auth`
  contains no `pam_systemd_home` line **[VERIFIED host]**, i.e. homed is
  not in use here.

### 20. Exact unlock lifecycle (corrected) [VERIFIED source]

This resolves the §8-vs-§17 contradiction: §17 was right that the daemon
calls logind `UnlockSession`; the Phase 1 §8 sentence ("must never …
Shell deactivates itself on VerificationComplete") was **wrong** and has
been corrected in place.

1. User submits password → `AuthServicesLegacy._handleAnswerQuery`
   (`js/gdm/authServicesLegacy.js:99–112`) →
   `ShellUserVerifier.call_answer_query(service, answer)` → libgdm proxy
   `UserVerifier.AnswerQuery` on the private bus → daemon completes the
   held worker invocation (`gdm-session.c:3277–3292` in GDM;
   `answer_pending_query`).
2. Worker PAM conversation returns the answer → `pam_authenticate`
   concludes → acct/chauthtok/setcred (§22) → daemon emits
   **`VerificationComplete(service)`** on the private bus
   (`gdm-session.c` establish-credentials callback, 51.2 same shape).
3. **Shell client side:** `UserVerifier` signal →
   `AuthServices` (`js/gdm/authServices.js:330,386–388`) →
   `ShellUserVerifier._verificationComplete = true` + emit
   (`js/gdm/userVerifier.js:444–447`) → `AuthPrompt._onVerificationComplete`
   (`js/gdm/authPrompt.js:690–705`): status `VERIFICATION_SUCCEEDED`, UI
   fades, emits AuthPrompt's own `verification-complete` signal.
   **In the unlock path nothing consumes that signal to deactivate the
   shield** — `UnlockDialog` never connects it (contrast `LoginDialog`,
   `js/gdm/loginDialog.js:440`, which starts the login session on it).
   The shield stays up, prompt faded, awaiting deactivation.
4. **Daemon side (the load-bearing step):** on worker success the daemon
   emits `Reauthenticated` internally and the manager calls
   `switch_to_compatible_user_session` → logind
   **`Manager.UnlockSession(session_id)`** (`session_unlock`,
   `gdm-manager.c:321–351,714–768`; temporary-channel equivalent at
   `:1102–1126`), plus `ActivateSessionOnSeat` VT activation in the
   existing-session path.
5. **logind:** `bus_session_method_lock` (polkit `lock-sessions`, session
   owner exempt) → `session_send_lock(false)` emits
   **`org.freedesktop.login1.Session.Unlock`** signal
   (`logind-session-dbus.c:273–300,893–911`). Logind does **not** itself
   change `LockedHint` here.
6. **Shell consumes the signal:** `ScreenShield._getLoginSession`
   (`screenShield.js:151–160`) connected `Unlock → deactivate(false)` →
   `dialog.finish(onComplete)` drains pending verifier messages →
   `_continueDeactivate` → `_completeDeactivate` →
   **`_setLocked(false)` → `SetLockedHintAsync(false)`** to logind
   (`screenShield.js:172–183`). 
7. **Who changes `LockedHint`? Only Shell**, via
   `org.freedesktop.login1.Session.SetLockedHint` (owner-only enforced
   logind-side, `logind-session-dbus.c:334–364`), in both directions
   (`_setLocked(true)` on lock, `false` on deactivate). Other clients
   (gsd, the user's material-screensaver logind monitor, …) observe the
   property change and/or the `Lock`/`Unlock` signals.

Failure path: `VerificationFailed` → Shell retry/reset logic
(`authServices.js:400–417`); no logind calls; shield remains. Cancel:
Shell `cancel()` → verifier `Cancel()` → daemon stops conversations,
kills workers, emits `ConversationStopped`/`Reset`; shield remains
locked. Disconnect: daemon closes the channel (and, for GDM temporary
channels, the transient session, `gdm-manager.c:1026–1082`).

**Corrected rule for compat:** after its PAM worker succeeds the daemon
must (a) emit `VerificationComplete(service)` on the private bus, then
(b) call logind `UnlockSession(captured_session_id)` as root, then
(c) close the channel after the client disconnects or a short grace
timeout. Omitting (b) leaves the shield up forever with a faded prompt —
this is a correctness requirement, not an optimisation. **[VERIFIED]**

### 21. Final private-channel security model [VERIFIED + design]

This supersedes the uid-only/pid-binding ambiguity between §11 (GDM
behaviour), §14 (threat model) and §17 (summary). **Final compat
protocol (normative):**

1. **System-bus validation (synchronous, in the method handler, no awaits
   between steps):** peer credentials via `GetConnectionCredentials`
   (pid `P`, uid `U` — kernel-supplied, unspoofable at that instant);
   immediately `pidfd_open(P)` and record `/proc/P/stat` starttime;
   resolve `username → U1` with `getpwnam_r`, require `U == U1` else
   `AccessDenied`; resolve logind session by pid (login1
   `GetSessionByPID(P)`), require session owner uid == `U`, `Class=user`,
   graphical (`Seat` set, `Type` ∈ {wayland, x11}), not `closing`;
   if `GetSessionByPID` fails because the caller runs under `user@`
   services rather than a session scope (the gnome-shell case GDM main
   hardened against, `gdm-manager.c:618–632`), fall back to: exactly one
   logind session for `U` meeting the same class/seat/type criteria —
   use it; zero or ≥2 candidates → `AccessDenied`. **[VERIFIED GDM
   precedent; fallback rule is compat design]**
2. **Channel creation:** one active channel per logind session id (a new
   request for the same session closes the previous channel — mirrors
   GDM's per-pid transient keying while also covering multiple Shell
   instances, which necessarily have distinct logind sessions).
   Private `GDBusServer` on `unix:dir=/run/sddm-gnome-compat/reauth`
   (dir `0711`, socket `0666`, random name+GUID — mirror
   `gdm_dbus_setup_private_server`), `GDBusAuthObserver`
   `authorize-authenticated-peer` accepts **iff** peer credentials show
   uid == `U` **and** pid == `P` **and** `/proc/P/stat` starttime still
   equals the captured value **and** the pidfd is not signalled
   (sender still alive). First accepted connection wins; all later
   connection attempts are rejected and closed. Export `UserVerifier`
   skeleton at `/org/gnome/DisplayManager/Session` on that connection
   only.
3. **Why both pid and uid (resolving the discrepancy):** GDM's outside
   server checks uid only (`allow_user_function`,
   `gdm-session.c:2108–2134`) **[VERIFIED]** — sufficient for GDM because
   its channel ownership is anchored in its own session objects.
   Compat has no pre-existing session object, so it anchors identity at
   the system-bus call instead: pid+uid from kernel credentials at
   validation time, pidfd+starttime to bind that *process instance*
   across the gap to private-bus connect. `AUTH EXTERNAL` is **not**
   trusted as identity by itself: it merely transports the claimed uid
   for the server to verify via `SO_PEERCRED` peer credentials — the
   check in step 2 uses those kernel credentials (pid *and* uid), never
   client-claimed strings `[VERIFIED mechanism; design application]`.
4. **Race analysis:** pid reuse between validation and connect is
   defeated by pidfd+starttime (a reused pid has a different starttime
   and is a different pidfd); sender exit is detected via pidfd
   poll/`POLLHUP` and by connect-time credential mismatch, closing the
   channel; session substitution is defeated by capturing the logind
   session *object path/id* at validation and re-checking ownership at
   `BeginVerificationForUser` and again before the `UnlockSession`
   call. Simultaneous channels for the same session are serialised by
   the one-active-channel rule (step 2).
5. **Residual risk (explicit):** a malicious process running as the
   *same uid* that can observe the validated shell's D-Bus reply (e.g.
   via ptrace of the shell, or by being its parent) already owns the
   session's credentials and keyring — pid binding raises the bar
   against *other* same-uid processes racing the socket but cannot
   defend against same-uid code execution in the session, which is
   outside any lock screen's power (same residual as GDM). **[LIKELY]**
   Cross-uid attacks (the realistic boundary) are fully blocked by
   kernel credentials + pidfd binding + logind ownership checks.
   Strict pid binding **is** practical in GLib (`g_credentials_get_unix_pid`
   + `pidfd_open(2)`), so no weaker fallback model is needed.

### 22. Exact Fedora PAM service design [VERIFIED host files + design]

Installed Fedora 45 facts used below (read-only inspection):
`password-auth` (authselect-generated, profile `local` +
`with-fingerprint`): `pam_env`, `pam_faildelay delay=2000000` (2 s),
`pam_unix sufficient nullok`, `pam_deny required`; account:
`pam_unix required` only — **no `pam_faillock` lines on this host**;
password: `pam_pwquality requisite` → `pam_unix yescrypt shadow nullok
use_authtok` → `pam_deny`; session includes `pam_systemd`.
`fingerprint-auth`: `pam_fprintd [success=done default=bad]`, account
`pam_unix`+`pam_permit`, password `pam_deny` only. Installed
`gdm-password`/`gdm-fingerprint` mirror these via their substacks
(`include` + trailing `pam_deny`), plus keyring/oo7 auth lines and full
session stacks —-login-only concerns the compat services must *not*
inherit.

**Proposed compat package files (documented here, not installed):**

`/usr/lib/pam.d/sddm-gnome-unlock-password`:
```
#%PAM-1.0
# sddm-gnome-compat reauthentication (password). Verification only:
# no session stack by design (see RESEARCH.md §22).
auth        include       password-auth
auth        required      pam_deny.so
account     required      pam_nologin.so
account     include       password-auth
password    include       password-auth
password    required      pam_deny.so
```

`/usr/lib/pam.d/sddm-gnome-unlock-fingerprint`:
```
#%PAM-1.0
# sddm-gnome-compat reauthentication (fingerprint). Verification only.
auth        include       fingerprint-auth
auth        required      pam_deny.so
account     required      pam_nologin.so
account     include       fingerprint-auth
password    required      pam_deny.so
```
(its `password` stack intentionally denies token changes, mirroring
`fingerprint-auth` itself.)

**Worker PAM sequence (normative, mirroring GDM 51.2
`gdm-session-worker.c` authenticate/authorize/accredit):**

1. `pam_start(mapped_service, username, conv)`; set `PAM_TTY` from the
   captured logind session's `TTY` (may be empty for wayland seats —
   harmless for the included stacks). **[design, following GDM worker
   tty handling]**
2. `pam_authenticate(flags)` with `PAM_DISALLOW_NULL_AUTHTOK` iff
   mechanism == password (51.2 `:1388–1392`; fingerprint passes 0).
   Unknown-user is collapsed to auth-error and never distinguished in
   client-visible messages (51.2 `:1424–1456` region).
3. `pam_acct_mgmt(same flags)` (51.2 `:1465–1470`). If
   `PAM_NEW_AUTHTOK_REQD` and not a program session:
   `pam_chauthtok(PAM_CHANGE_EXPIRED_AUTHTOK)` (51.2 `:1476`) — the
   conversation relay transparently carries the new-password prompts.
   **Reauth override [VERIFIED]:** after the acct/chauthtok step, if
   `is_reauth_session`, force `PAM_SUCCESS` (51.2 `:1490–1492`) —
   expired *and* acct-failed accounts still unlock (the user already
   authenticated at login; a disabled-after-login account is a policy
   decision GDM has already made — compat replicates it deliberately
   and documents it, rather than inventing stricter semantics that
   would strand legitimate users). Auth-stage failures (wrong password,
   faillock preauth when enabled) are **not** overridden.
4. `pam_setcred(PAM_REINITIALIZE_CRED)` (51.2 establish-credentials:
   reauth uses REINITIALIZE, login uses ESTABLISH; setcred failure is
   likewise overridden to success for reauth — 51.2 worker accredit
   path). Then daemon emits `VerificationComplete`.
5. **Never** `pam_open_session`/`pam_close_session` (would create a
   second logind session and re-run session/keyring hooks — GDM reauth
   provably never reaches `pam_open_session`, 51.2 `:2453` is login-only
   flow, and `StartProgram` is refused in reauth at `:3100–3107`).
   `pam_end(status)` on every path; wipe answer buffers in the
   conversation callback after copying into `pam_response`.

**Attempt accounting:** on this host there is *no* `pam_faillock` in
either stack **[VERIFIED host]**, so failed unlock attempts are throttled
only by `pam_faildelay` (2 s per authentication, inherited via
`password-auth`) plus compat-side caps: max 5 failed authentications per
channel, then channel closes (Shell must open a fresh channel for the
next attempt — physical presence + system-bus validation again). If an
administrator enables authselect `with-faillock`, the included stacks
inherit `preauth`/`authfail` tallying automatically **[LIKELY]**.

**Cancellation/timeout/cleanup:** daemon closes the worker socketpair
and `SIGTERM`s the worker (with `PR_SET_PDEATHSIG` backstop, mirroring
`gdm-session-worker-job.c` child setup); per-conversation deadline
150 s and per-answer wait 120 s (Shell's dialog idles out at 120 s —
`unlockDialog.js` `IDLE_TIMEOUT`); on expiry/cancel/disconnect the
daemon emits `ConversationStopped` (if the client is still there),
reaps the worker, and expects a fresh `BeginVerification*` for any retry
on the same channel (Shell's reset flow), up to the failure cap.

### 23. Verified D-Bus protocol specification

#### 23.1 Interfaces (installed libgdm, Fedora `gdm-51.2-1.fc45` — `rpm -qf` on the typelib) [VERIFIED host]

Dumped non-privilegely from `/usr/lib64/girepository-1.0/Gdm-1.0.typelib`
with `tests/protocol_probe.py` (see §23.3):

```
org.gnome.DisplayManager.Manager @ /org/gnome/DisplayManager/Manager
  RegisterDisplay() -> ()
  RegisterSession() -> ()
  OpenSession() -> (address s)
  OpenReauthenticationChannel(username s) -> (address s)
  property Version (s) [read]

org.gnome.DisplayManager.UserVerifier @ /org/gnome/DisplayManager/Session
  EnableExtensions(extensions as) -> ()
  BeginVerification(service_name s) -> ()
  BeginVerificationForUser(service_name s, username s) -> ()
  AnswerQuery(service_name s, answer s) -> ()
  Cancel() -> ()
  signals: ConversationStarted(s), ConversationStopped(s),
           ReauthenticationStarted(pid_of_caller i), Info(s,s),
           Problem(s,s), InfoQuery(s,s), SecretInfoQuery(s,s),
           Reset(), ServiceUnavailable(s,s), VerificationFailed(s),
           VerificationComplete(s)

org.gnome.DisplayManager.UserVerifier.ChoiceList  (same object path)
  SelectChoice(service_name s, choice s) -> ()
  signal ChoiceQuery(service_name s, prompt_message s, list a{ss})

org.gnome.DisplayManager.UserVerifier.CustomJSON  (same object path)
  Reply(service_name s, reply s) -> ()
  ReportError(service_name s, error s) -> ()
  signal Request(service_name s, protocol s, version u, request s)
```

Object path confirmed in libgdm source (`SESSION_DBUS_PATH
"/org/gnome/DisplayManager/Session"`, `gdm-client.c:37` in both main and
51.2) **[VERIFIED]**.

#### 23.2 Semantics, ordering, errors

- **Private-bus authentication:** libgdm connects with
  `G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT`
  (`gdm-client.c:437–442` main) to the address returned by
  `OpenReauthenticationChannel`; the server side authenticates via
  `GDBusAuthObserver.authorize-authenticated-peer` with peer credentials
  (GDM: uid-only for clients, uid 0-or-allowed for workers — compat:
  pid+uid+starttime per §21). **[VERIFIED]**
- **Ordering:** `EnableExtensions` (libgdm, at verifier creation when
  Shell enabled extensions) → `BeginVerification*` (per service, may be
  concurrent across services) → `ConversationStarted` (daemon, after
  worker registration) → `SecretInfoQuery`/`InfoQuery`/`ChoiceQuery`/
  `Request` prompts ↔ `AnswerQuery`/`SelectChoice`/`Reply` answers →
  exactly one of `VerificationComplete` / `VerificationFailed` (+
  `ConversationStopped`) per conversation → daemon-initiated logind
  `UnlockSession` on success (§20) → channel close. `Reset` is emitted
  by the daemon when a conversation stops while the client stays
  connected (Shell re-begins verification on it). **[VERIFIED]**
- **Errors:** `OpenReauthenticationChannel` with no resolvable
  sender/session → `org.freedesktop.DBus.Error.AccessDenied`
  (`gdm-manager.c:1264–1267`; Shell branches on exactly this name,
  `userVerifier.js:359–365`). Duplicate/active service on
  `BeginVerification*` → worker-spawn failure reported as
  `org.freedesktop.DBus.Error.SpawnFailed`
  (`gdm-session.c:1508–1513` + duplicate check at `:2523–2545`).
  Worker PAM unavailable (`PAM_AUTHINFO_UNAVAIL`/`PAM_MODULE_UNKNOWN`)
  surfaces to Shell as remote error
  `org.gnome.DisplayManager.SessionWorker.Error.ServiceUnavailable`,
  which `authServices.js:461–465` checks by exact name to mark the
  mechanism unavailable; mid-conversation unavailability uses the
  `ServiceUnavailable(service, message)` **signal** instead
  **[VERIFIED shell-side expectations]**. `RegisterSession/Display`
  unknown-method errors are explicitly tolerated by Shell
  (`loginManager.js` register helpers). Compat must reproduce the
  AccessDenied and ServiceUnavailable names exactly; SpawnFailed for
  duplicate/spawn failures **[design mirroring VERIFIED GDM names]**.
- **Multiple conversations:** keyed by service name per verifier object
  (GDM `conversations` hash); Shell starts mechanisms sequentially but
  they then run concurrently, first success wins, Shell cancels the rest
  via `Cancel()`. **[VERIFIED]**
- **Cancel/disconnect:** `Cancel()` stops all conversations on that
  verifier (workers `SIGTERM`, pending queries completed with error);
  private-bus disconnect closes the channel and (GDM temporary channels)
  the transient session object. **[VERIFIED]**

#### 23.3 Protocol probe (test client, not a daemon)

`tests/protocol_probe.py` (committed with this phase) is a
non-privileged client that (a) dumps the four interface signatures above
from the installed typelib and (b) with `--probe-version` performs
Shell's exact `canLock()` probe. Run on this host (SDDM active), output
concludes: bus names present = `['org.freedesktop.DisplayManager']`;
`Version` probe fails `ServiceUnknown: The name is not activatable` →
gate FAIL. **[VERIFIED host]** It intentionally never opens a
reauthentication channel or starts verification.

#### 23.4 `Version = "3.6.0"` safety

`versionCompare(required, reference)` (`loginManager.js` main `:25–36`,
51.2 identical) compares dot-separated numerics segment-by-segment over
the *required* segments and returns true if required ≤ reference;
`"3.6.0"` vs required `"3.5.91"`: 3==3, 6>5 → pass. Grep across
gnome-shell (js+src), libgdm, gdm common, and gnome-session finds this
call site as the **only** consumer of `Manager.Version`
**[VERIFIED]**. Advertising the real GDM version (`51.2`) is rejected:
it falsely claims GDM feature levels future Shell versions may gate on
(Register/OpenSession semantics evolved across releases). `"3.6.0"` is
the minimal honest advertisement — it claims only the post-3.5.91
protocol this implementation actually speaks (reauth channel included,
implemented unconditionally regardless of advertised version).
**[LIKELY safe; future-proofing note: bump only when implementing the
feature a future threshold implies.]**

### 24. Corrected architecture diagram

```
LOCK:   Super+L ─► gsd media-keys ─► org.gnome.ScreenSaver.Lock (public svc)
        ─► proxy ─► Shell ScreenSaverDBus ─► ScreenShield.lock()
        [requires shield ⇒ requires canLock() ⇒ org.gnome.DisplayManager owner]

UNLOCK: Shell (libgdm Gdm.Client)
          ─OpenReauthenticationChannel(user)─► compat Manager (system bus)
          ◄─ private unix socket address ───── sender pid/uid/session validated
          ─connect (AUTH EXTERNAL, pid+uid+starttime checked)─► compat verifier
          ─BeginVerificationForUser("gdm-password", user)─► compat
          ◄─ ConversationStarted → (fork PAM worker: pam_authenticate …)
          ◄─ SecretInfoQuery(service, "Password: ")
          ─AnswerQuery(service, answer)─► compat ─► worker pam_response
          ◄─ VerificationComplete(service)
          compat ─UnlockSession(session_id)─► logind ─Session.Unlock signal─► Shell
          Shell: deactivate() → _setLocked(false) → SetLockedHint(false)

FREEZE: systemd-sleep ─FreezeUnit(user.slice)─► PID1        (sleep only)
        systemd-homed ─FreezeUnit(user-<uid>.slice)─► PID1  (homed-lock only)
        (normal lock: nobody freezes anything — §19)
```

### 25. Remaining implementation blockers and decision

**Blockers resolved by this phase:** freeze setter/semantics (§19,
including Fedora 51.2 build evidence), unlock-signalling contradiction
(§20 — daemon `UnlockSession` call is mandatory and load-bearing),
private-channel identity protocol (§21 — pidfd+starttime+uid+logind
session binding, resolving the pid-vs-uid discrepancy in favour of
strict binding), Fedora PAM service design incl. faillock absence on
this host (§22), exact libgdm wire protocol + probe client (§23),
`Version="3.6.0"` rationale (§23.4).

**Remaining — VM-gated implementation tests, not design blockers:**
(1) golden D-Bus trace under GDM confirming no `OpenSession`/system-bus
verifier use during unlock (source says none); (2) exact logind
`Session.State` while locked and `GetSessionByPID` behaviour for shell
pids in user services (fallback rule in §21.1 may or may not trigger —
either way specified); (3) SDDM `SwitchToGreeter` VT choreography for
switch-user; (4) fingerprint prompt quirks under a root worker;
(5) confined-user SELinux behaviour; (6) homed-backed users are an
explicit non-goal for the MVP (§19.4). Physical `Super+L` on the current
host remains unperformed by design (no-experiment constraint); passive
evidence is already conclusive (§2).

**Decision: Option B is safe and sufficiently validated to begin
implementation — in a VM/sandbox only, password mechanism first.**
Minimum implementation scope: §17 as amended by §§20–22 (Manager+
temporary private channel with §21 binding, `UserVerifier` password
mechanism with §22 PAM sequence, logind `UnlockSession` on success,
`CreateTransientDisplay` → SDDM `SwitchToGreeter`, own D-Bus policy +
PAM files + unit + SELinux contexts). Mandatory security gates before
any host deployment: §15 tests 1–4, 6, 8, 12 plus the §15 negative
tests (cross-uid denial, same-uid race, cross-username binding,
bogus-service denial) and a clean SELinux AVC log for the unlock flow.
No implementation was started in this phase.

---

## Phase 3 — Implementation Results (2026-12-16, addendum)

Scope honoured: work on `main` only (issue #1), no DM/PAM/SELinux changes
on the host, all runtime experiments in a disposable Fedora 45 VM
(cloud image + explicit GNOME package list, QEMU/KVM, SSH + QMP control,
screenshots via QMP screendump). Tags below: **[VERIFIED]** = observed in
test output/journal/screenshot this phase, **[UNVERIFIED]** = not yet
demonstrated.

### 26.1 What was built

- `src/main.c` — daemon: owns `org.gnome.DisplayManager`
  (`DO_NOT_QUEUE`, exits if GDM owns it), `Manager` (`Version="3.6.0"`,
  `Register*` no-op-success, `OpenSession` → `AccessDenied`,
  `OpenReauthenticationChannel` with §21 validation: kernel pid/uid via
  `GetConnectionCredentials`, immediate `pidfd_open` + `/proc` starttime,
  username-uid binding, logind session resolution, per-uid rate limit,
  one channel per logind session), private `GDBusServer` per channel
  (`0711` dir, `0666` socket, explicit GUID — GLib asserts on NULL GUID),
  `UserVerifier` (+ChoiceList/CustomJSON objects registered at accept),
  service allowlist (`gdm-password` only; fingerprint/smartcard →
  `...SessionWorker.Error.ServiceUnavailable` method error), forked PAM
  workers, `VerificationComplete` → logind `UnlockSession(captured_id)`,
  `LocalDisplayFactory` → SDDM `Seat.SwitchToGreeter`.
- `src/worker.c` — PAM worker (below), plus a compile-time
  `COMPAT_TESTING` non-root test mode (refuses euid 0; absent from
  production binaries — verified by `strings`).
- `src/compat.h` — socketpair framing, pidfd/starttime helpers.
- `Makefile` (`make`, `make test-build`, `make install`),
  `packaging/` (unit with `Before=display-manager.service`, D-Bus policy,
  two PAM files, RPM spec), `tests/{protocol_probe.py,fake_logind.py,test_protocol.py}`.

### 26.2 Deviations from §17 found necessary during implementation

1. **logind property shapes (real logind ≠ man-page skim):**
   `Session.User` is `(uo)` and `Session.Seat` is `(so)`, and session id
   comes from the `Id` property — object paths are escaped differently
   for sessions (`_31`) vs users (`_1000`). Daemon now parses `(uo)`/`(so)`/
   `Id` properties directly, never path suffixes. **[VERIFIED VM]**
2. **`GetSessionByPID` almost always fails for gnome-shell** (pid lives in
   `user@1000.service`, not a session scope — the exact case GDM main
   hardened against). The `ListSessionsEx` fallback (exactly-one graphical
   user session for the uid) is therefore the *primary* path in practice.
   **[VERIFIED VM: fallback exercised on every real unlock]**
3. **Boot race:** SDDM autologin can start the shell before a
   `graphical.target`-wanted compat service acquires the name, leaving
   that shell's shield permanently null (`canLock()` is probed once).
   Fixed by `Before=display-manager.service` in the unit. **[VERIFIED VM]**
4. PAM worker sequence as §22, including `pam_setcred(PAM_REINITIALIZE_CRED)`
   with reauth success override — resolved from GDM 51.2 worker sources
   (establish-credentials handler), not skipped. `pam_open_session` never
   called. **[VERIFIED source + VM journal `pam_unix(sddm-gnome-unlock-password:auth)`]**

### 26.3 Test results

**Host protocol suite** (`make test-build && python3 tests/test_protocol.py`,
private bus + fake logind): **35/35 PASS** — Version/Register, wrong-user
denials, same-uid different-pid private-bus rejection, service allowlist,
happy-path complete+`UnlockSession` recorded, cancel/disconnect cleanup
(no leaked workers), `CreateTransientDisplay`→`SwitchToGreeter`, deny and
unavailable modes. **[VERIFIED]**

**VM integration** (Fedora 45 cloud image, GNOME 51.2, SDDM + compat,
autologin sessions, QMP keystrokes/screenshots, SSH journals):

| Test | Result |
|---|---|
| GDM baseline lock → wrong pw rejected → correct unlocks | **PASS** [VERIFIED screenshots + `LockedHint` toggle] |
| SDDM baseline (no compat): "Screen Lock disabled" notification, `Super+L` no-op (`gsd-media-keys: Couldn't lock screen: ServiceUnknown`), `lock-warning-shown` present | **PASS (bug reproduced)** [VERIFIED] |
| SDDM+compat: no lock-disabled notification, `lock-warning-shown` absent, clean `Registering session/display` | **PASS** [VERIFIED] |
| Lock engages (`LockedHint=yes`, blanked shield) | **PASS** [VERIFIED] |
| Wrong password rejected by real PAM (`pam_unix(sddm-gnome-unlock-password:auth): authentication failure`), still locked | **PASS** [VERIFIED journal + screenshot] |
| Correct password unlocks (desktop restored, `LockedHint=no`) | **PASS** [VERIFIED screenshot] |
| Second lock/unlock cycle after reboot (binary/sha persisted) | **PASS** [VERIFIED] |
| Service restart **while locked**, then correct password unlocks | **PASS** [VERIFIED] |
| Idle auto-lock (60 s idle-delay, lock-delay 0 → `IdleHint`+`LockedHint` yes) | **PASS** [VERIFIED] |
| Suspend/resume (`rtcwake -m mem -s 20`) | **INCONCLUSIVE** — guest kernel hung in suspend-devices (`serial.log`: freezing completed, then stuck at console suspend; QEMU reports guest *not* suspended; RTC wake never fired). VM/virtio-gpu environment limitation, unrelated to compat (hang precedes any compat involvement; systemd-sleep's `user.slice` freeze is DM-independent). Recovered via QMP reset. Bare-metal retest required. **[VERIFIED observation, cause LIKELY virtio-gpu/kernel]** |
| Physical `Super+L` via QMP send-key | Worked in GDM baseline and first compat lock; flaky thereafter (keypress sometimes not grabbed — VM input timing). The identical D-Bus `org.gnome.ScreenSaver.Lock` path gsd uses was verified directly. **[VERIFIED]** |
| SELinux AVCs during unlock flows (enforcing, Workstation/unconfined user) | none observed (`ausearch -m avc`: no matches) **[VERIFIED]**; confined-user spins **[UNVERIFIED]** |
| Worker leaks after cancel/disconnect/restart | none (`ps --ppid <daemon>` empty) **[VERIFIED]** |

Bugs found by testing and fixed before final verification: GLib 2.90 API
signatures (error-domain registration, `get_property` return,
`close_sync`/`emit_signal` arity, `register_object`/`server_new_sync`
args); `g_variant` credentials dict type `(a{sv})`; `ListSessionsEx`
format string; logind `(uo)`/`(so)`/`Id` property parsing (above);
explicit GUID for `GDBusServer`; `g_signal_connect_object` misuse crash;
session-id hash double-free; boot-ordering race. **[VERIFIED — each
reproduced then re-tested]**

### 26.4 Definition-of-done assessment

**Met** for the password-only MVP in the VM: GNOME Shell 51.2 under an
SDDM-launched Fedora 45 session activates its native lock screen and
unlocks through the compatibility service with real PAM authentication;
incorrect passwords are rejected. **Not yet demonstrated:** suspend/resume
(inconclusive above), fingerprint/smartcard (by design), confined-user
SELinux, homed users, multi-user switching end-to-end (protocol-tested
only), and any bare-metal behaviour. **The service is not installed on
the host** and must not be deployed daily until the suspend/resume
bare-metal test and a clean-shutdown host trial pass.

### 26.5 Remaining work before daily-machine deployment

1. Bare-metal (or virtio-vga QEMU) suspend/resume + lid-close test.
2. `rpmbuild` validation of `packaging/sddm-gnome-compat.spec` in mock/VM
   (spec written, not yet build-tested) and SELinux file-context packaging
   if AVCs appear on confined spins.
3. Fingerprint mechanism (wire `gdm-fingerprint` → compat PAM service
   already packaged) and multi-user switch end-to-end VM test.
4. Host trial with tty rescue documented (`SDDM-LOCK-TEST.txt` pattern),
   then consider upstream engagement (Option A convergence).

---

## Phase 4 — Security Audit, Packaging Validation, Deployment Readiness (2026-12-16, addendum)

Scope honoured: no feature expansion, host untouched (no installs, no
DM/PAM/SELinux changes on the physical machine), all runtime validation
in the disposable Fedora 45 VM from Phase 3. Tags as before.

### 27.1 Private socket security (before → after)

- **Before:** GDBusServer socket chmod `0666` (world-connectable at the
  filesystem layer; security rested entirely on the auth observer).
  Directory `/run/sddm-gnome-compat/reauth` mode `0711`.
- **After [VERIFIED code + host tests]:** socket `chown(uid, -1)` +
  `chmod 0600` immediately after creation, before the address is
  returned to the caller — the legitimate client (gnome-shell, same uid)
  is unaffected; the observer checks (peer pid == captured pid, peer uid
  == channel uid, starttime match, pidfd alive) are unchanged and remain
  the primary boundary (root bypasses fs perms and is still rejected by
  the observer — tested). GDM's own private servers use `0666` + uid-only
  observer (`gdm-dbus-util.c:83–107`, `allow_user_function`); compat is
  now stricter at both layers. **[VERIFIED]**
- **Tests [VERIFIED]:** socket mode/owner asserted (`0600`, uid ==
  caller); same-uid different-pid connection rejected; root (uid 0)
  connection rejected despite CAP_DAC_OVERRIDE; kill -9 mid-conversation
  leaves no worker processes (PDEATHSIG) and the stale socket is removed
  by the next daemon startup's cleanup (only `dbus-*` entries in the
  runtime dir are unlinked); client disconnect mid-conversation cleans
  worker + socket. Repeated channel creation is exercised throughout
  the suite (>15 channels across scenarios) without leaks; an explicit
  fd-count assertion was not implemented **[UNVERIFIED micro-gap]**.

### 27.2 Authentication rate limiting

- **Before:** 5 failed attempts *per channel* — trivially resettable by
  opening a new channel (bounded only by the 10/min channel-creation
  limit and PAM's 2 s `pam_faildelay`).
- **After [VERIFIED code + tests]:** per-uid failure window persisted
  across channels in daemon memory (defaults: 5 failures / 120 s,
  `--fail-limit`/`--fail-window-sec` or `COMPAT_FAIL_LIMIT`/
  `COMPAT_FAIL_WINDOW_SEC`); `BeginVerification*` is refused with
  `org.freedesktop.DBus.Error.Failed` ("too many failed authentication
  attempts") *before* any PAM attempt (and therefore records no new
  failure, so the window always drains); a success clears the history.
  Memory is bounded (pruned on access, ≤64 timestamps/uid, entries
  removed when drained). Residual: daemon restart clears the counter
  (restarting the daemon already requires root). Host tests: limit
  blocks the 4th Begin after 3 failures across channels (test limit=3,
  window=10 s) and recovery succeeds after the window. VM: wrong-password
  attempts through real PAM additionally incur `pam_faildelay` 2 s each.
  On this Fedora profile there is **no `pam_faillock`** in
  `password-auth` **[VERIFIED host]**, so the daemon window is currently
  the only cross-channel brake; with `with-faillock` authselect profiles
  the included stacks inherit faillock automatically **[LIKELY]**.

### 27.3 PAM correctness in the VM (real stacks)

- **Expired password [VERIFIED]:** `chage -d 0` on the VM user → lock →
  submit current password → journal
  `pam_unix(sddm-gnome-unlock-password:account): expired password for user sakib (root enforced)`
  → Shell forced-change flow (`Current password:` → `New password:` →
  `Retype new password:`, all relayed by the compat worker) →
  `pam_unix(...:chauthtok): password changed for sakib` → unlock
  succeeds with the *new* password; old password then rejected at auth
  stage and new password accepted on the next cycle. `chage -l`
  confirms the change took effect. This matches GDM 51.2 source order
  (authenticate → acct → conditional chauthtok → reauth override →
  setcred-REINITIALIZE override). Intentional-faithful divergence from a
  login stack: **no session stack** exists in the compat services, so
  `pam_open_session` can never run (worker also never calls it);
  `pam_setcred(PAM_REINITIALIZE_CRED)` *is* called, mirroring GDM reauth.
- **Locked account [VERIFIED]:** `usermod -L` → unlock attempt with the
  correct password is rejected at the *authenticate* stage (locked
  account never reaches acct override), dialog stays locked, SSH login
  likewise denied; after `usermod -U` the same password unlocks.
  (Account recovered offline via shadow edit after the test locked the
  VM user out of SSH — see §27.5 note.)
- **Disabled/expired distinction:** `pam_acct_mgmt` failures are
  overridden for reauth exactly as GDM (51.2 worker), but authenticate-stage
  failures (wrong password, locked account, faillock preauth when
  enabled) are not. Documented in §22; VM-verified for the expired and
  locked cases above.
- **Cancellation/timeout [VERIFIED]:** protocol-level cancel (host suite:
  `ConversationStopped`, no leaked worker, channel reusable); VM
  conversation-timeout test with a 15 s drop-in deadline: worker was
  killed on deadline (journal `conversation gdm-password timed out`),
  lingered a few seconds before disappearing (observed; precise cause
  **[UNVERIFIED]** — likely reap scheduling under load; no leak
  ultimately), Shell auto-rebegan and a subsequent correct password
  unlocked. Daemon kill -9: workers die via `PR_SET_PDEATHSIG`
  (host-tested, no orphans).

### 27.4 RPM packaging (built and exercised in the VM)

- `rpmbuild -bb` succeeds on Fedora 45 (after fixing: Makefile multi-source
  `install -D` → explicit `-d`+install; undefined `%{_pamdir}` → explicit
  `/usr/lib/pam.d`; `%doc` double-ownership → explicit doc file list).
  **[VERIFIED]**
- **Package-level `Conflicts: gdm` removed** (it blocked installation
  alongside GDM20 — reproduced in VM): runtime exclusion is via the
  unit's `Conflicts=gdm.service` plus the daemon refusing to run when
  the name is already owned. GDM remains installable as rollback.
  **[VERIFIED]**
- Install alongside GDM ✓; `%systemd_post` preset leaves the service
  **disabled by default** (explicit admin enable required) ✓;
  upgrade 0.1.0-1 → locally rebuilt 0.1.0-2 ✓ (service restart via
  `%systemd_postun_with_restart`); uninstall removes binary/unit/policy/
  PAM/docs/licenses with nothing left behind ✓. Lock/unlock verified
  against the RPM-installed daemon before upgrade. **[VERIFIED]**
- **SELinux:** manually labelling the binary `xdm_exec_t`
  (`semanage fcontext` + `restorecon`) transitions the service to
  `xdm_t`; lock/unlock then works with **zero AVCs** (enforcing).
  The unlabelled (`bin_t` → `init_t`) operation also worked on
  Workstation/unconfined, but `xdm_t` is the correct target domain.
  **Gap:** the RPM does not yet ship file contexts/policy to label the
  binary `xdm_exec_t` on a fresh system (manual `semanage` rule was used
  in the VM). A `sddm-gnome-compat-selinux` subpackage (or contexts via
  `selinux-policy` contribution) remains required before Fedora-repo
  quality packaging. Interim documented commands are in §27.6. **[VERIFIED behaviour; packaging gap acknowledged]**

### 27.5 CI

`.github/workflows/build.yml` (fedora:45 container): warning-free
production build → protocol probe (needs the `gdm` package installed
for the typelib — caught by CI itself) → `make test-build` + full
protocol/security suite as a non-root user (test-PAM mode refuses root
by design; cross-UID root test skips where `doas` is unavailable).
**Latest run: all steps PASS** (run 49721101530, job green in 1m23s;
the one earlier failure was the missing-typelib probe step, fixed in
`9c61e44`). **[VERIFIED via `gh run watch`]**

### 27.6 Recovery documentation (verified in VM)

`SDDM-LOCK-TEST.txt` (repo root) contains the exact tty/SSH rollback
sequence: stop+disable compat → disable sddm → `enable --force gdm` →
`set-default graphical.target` → sync → reboot → verify
`Version` + lock/unlock. The sequence was executed end-to-end in the VM
(RPM uninstall + GDM restore + reboot + GDM lock/unlock cycle ✓),
with SSH root shells standing in for tty root logins (the tty login
itself was not separately exercised **[UNVERIFIED]**). Interim SELinux
labelling for manual installs (until a policy subpackage exists):
```
sudo semanage fcontext -a -t xdm_exec_t /usr/libexec/sddm-gnome-compat
sudo restorecon -v /usr/libexec/sddm-gnome-compat
sudo systemctl restart sddm-gnome-compat.service
```

### 27.7 Remaining blockers before physical-laptop testing

1. **Suspend/resume is still unverified** (VM kernel hang in
   suspend-devices with virtio-gpu; §26.3) — must be retested on bare
   metal or with a different VM GPU model before trusting lid-close.
2. **SELinux policy subpackage** so fresh RPM installs get `xdm_exec_t`
   by default (currently manual `semanage` step; `init_t` fallback works
   on Workstation but is broader than intended).
3. **RPM build in mock** (only `rpmbuild` in a dev VM so far) and the
   fd-count leak assertion noted in §27.1.
4. **Confined-user SELinux spins**, fingerprint mechanism, multi-user
   switch end-to-end, and homed users remain untested/out of scope.
5. Physical-keyboard `Super+L` reliability was flaky only through QMP
   injection; bare-metal keypress testing is part of the host trial.

**Deployment-readiness verdict:** the package + security + PAM + rollback
tests above pass in the VM, but the service is **not yet approved for the
daily host**. It is approved for a supervised bare-metal trial with the
§27.6 rollback path rehearsed, contingent on (1) and a normal
install→enable→lock/unlock→rollback cycle on that machine.

---

## Phase 4.1 — Rate-Limit Pruning and Worker Lifecycle Hardening (2026-12-16, addendum)

Scope honoured: host untouched, no fingerprint/homed/suspend work,
packaging files unchanged (no RPM re-validation needed — see below).

### 28.1 Timestamp pruning bug (found by inspection) and fix

`prune_failures()` and `rate_limit_ok()` both pruned with
`g_array_remove_index_fast(arr, 0)` in a front-of-array loop.
`remove_index_fast` swaps the **last (newest) element into slot 0**, so
after the first expired entry was removed the loop saw a recent
timestamp at the front, stopped, and left any other expired entries
counted — indefinitely, until the newest entry itself aged out.
Concretely with window W and failures at T, T+2, T+4, T+6.6: at T+8.6
the T+2 entry was expired but still counted because T+4 (swapped to
the front at T+6.6) blocked the loop. The failure limit therefore
recovered late (bounded by the newest entry's expiry, not the oldest
relevant ones) and the channel-creation limiter had the same defect
delaying its recovery. **[VERIFIED by code inspection + mutation test]**

Fix: shared `prune_timestamps()` iterates backwards with
order-preserving `g_array_remove_index()`, removing every expired
entry wherever it sits and preserving survivor order; both limiters
use it. `rate_limit_ok()` additionally drops a per-UID entry when
pruning empties it (recreated on the next admitted attempt), so both
tables stay bounded by recent activity. `record_pam_failure()` still
caps at 64 timestamps/UID; the channel limiter is bounded by
`RATE_LIMIT_PER_MIN`. The channel window is now configurable
(`--rate-window-sec` / `COMPAT_RATE_WINDOW_SEC`, default 60, behaviour
unchanged) following the existing fail-limit/window option pattern —
this is what makes deterministic recovery tests possible.

**Regression tests [VERIFIED]:** new staggered failure-window test
(limit 3, window 6 s, absolute-time schedule with ≥0.5 s margins):
failures at T, T+2, T+4 block the next Begin; at T+6.6 only #1 has
expired and Begin is allowed (#4 recorded); at T+8.6 #2 has expired
too and Begin is allowed (#5) — the exact step the old code got wrong
— and the next Begin is blocked again, proving #3+#4+#5 are still
counted; at T+10.6 #3 expires, Begin allowed (#6), then blocked; at
T+17 everything has expired and Begin is allowed. A mutation run
(restoring the old `remove_index_fast` loop temporarily) failed
exactly at the T+8.6 check (`Begin refused: too many failed
authentication attempts`, 72/73), confirming the test catches the
bug; the fix was then restored. Channel-limiter recovery test
(window shortened to 3 s): 10 creations allowed, 11th refused
("too many reauthentication channels"), creation allowed again after
expiry (exercises empty-entry removal + recreation). Full suite
(73 checks incl. daemon-start checks) passed **3 consecutive runs**
on the fixed code. Channel-limiter *staggered* expiry is covered
indirectly: both limiters share `prune_timestamps()`, and the
failure-window test exercises staggered expiry through it.

### 28.2 Worker parent-death race (`spawn_worker`)

Child now: resets SIGTERM/SIGINT to `SIG_DFL` (the daemon's GLib
unix-signal handlers would otherwise be inherited until exec),
installs `PR_SET_PDEATHSIG`, then verifies `getppid()` still equals
the **pre-fork captured daemon PID** and `_exit(1)`s otherwise; a
failed `prctl` also exits. This closes the window where the daemon
dies between `fork()` and `prctl()` — previously such a worker was
orphaned to init with no death signal (it happened to self-terminate
on socket EOF, but that was incidental). FD handling and PAM behaviour
unchanged. **[VERIFIED code + VM §28.4]**

A dedicated regression test for the fork→prctl race itself was **not**
added: it cannot be triggered reliably from outside (the window is
microseconds, and an orphaned test-mode worker exits promptly on
socket EOF either way, so no externally observable difference is
deterministic). The reliable proxy — kill-9 with a live worker — is
covered by the host suite and re-verified in the VM (§28.4).

### 28.3 Private socket permission failure fails closed

Previously a failed `chown()` only logged a warning and the channel
was returned anyway (socket still at GDBusServer's default mode).
Now both `chown()` and `g_chmod()` results are checked: unless both
succeed (and a `unix:path=` address exists), the daemon logs the
failure, tears the channel down via `channel_close()` (server
stopped, socket unlinked, pidfd closed) and returns
`org.freedesktop.DBus.Error.Failed` ("could not secure
reauthentication channel") — no address ever reaches the caller, and
the server is not started before this point. **[VERIFIED]**

Test: test-build-only fault injection `COMPAT_TEST_SOCKET_PERM_FAIL`
(`chown`|`chmod`, compiled out of production — verified the string is
absent from the production binary). Both failure modes: creation
fails with the expected error, no `dbus-*` socket remains in the
runtime dir, and a normal channel works immediately afterwards.

### 28.4 VM regression (Fedora 45, new production binary)

Manual install of the new binary into the Phase-3 VM (packaging files
unchanged in 4.1, so no RPM rebuild was required by the conditional
in the task; binary sha256 matched host build, `xdm_exec_t` label
restored from the persisted fcontext rule): SDDM boot →
`Version="3.6.0"` → lock (`LockedHint=yes`) → correct password →
unlock (`LockedHint=no`), repeated cycles ✓. Kill-9 with a **live
worker** (worker spawned by partially typing in the lock dialog,
pid captured): `kill -9` on the daemon → worker terminated (journal
`pam_unix(...:auth): conversation failed` from the dying worker, no
compat processes remained afterwards), systemd restarted the
service, and after an Esc dialog reset the correct password unlocked
again; a further normal lock/unlock cycle passed; no SELinux AVCs.
Note: immediately after SIGKILL the Shell dialog held the stale
private connection and Enter alone did not re-open a channel — an
Esc reset (new prompt) recovered it; this mirrors libgdm client
behaviour on abrupt daemon death and is not a daemon defect
(graceful restart recovery was already verified in Phase 3).

### 28.5 Host validation summary (all actually run)

- Warning-free production build (`make`, `-Wall -Wextra -Werror`)
  and test build; fault-injection env string absent from production
  binary, present in test build.
- Full protocol/security suite: **73/73, three consecutive runs**
  (includes kill-9 worker-cleanup, cross-UID, socket-mode, cancel/
  disconnect leak checks from earlier phases).
- Mutation check: old pruning algorithm fails exactly the new
  staggered T+8.6 check (72/73) — see §28.1.
- VM: lock/unlock cycles + live-worker kill-9 cleanup + restart
  recovery + no AVCs (§28.4).
- RPM: **not rebuilt** — no packaging files changed in Phase 4.1
  (only `src/main.c`, `tests/test_protocol.py`, this document);
  Phase 4 RPM install/upgrade/uninstall/rollback results stand.

---

## Stage 3 — Embedded GLib/GDBus Integration into the SDDM Daemon (2026-12-16)

G2 approved (Option 2). Scope honoured: channel/Manager/UserVerifier
infrastructure inside the fork daemon; PAM worker remains a
fork+exec child (Stage 4's helper migration *not* started);
standalone `sddm-gnome-compat` byte-identical and still passing
73/73 on the host after all test-harness changes.

### 29.1 Implementation architecture

Fork patch `patches/fork/1000-gnome-compat-channels.patch` (from the
Stage-1 tree; applies cleanly, dry-run verified):

- `src/daemon/gnome/gnome-compat.{c,h}` — the proven standalone
  channel code (Manager, LocalDisplayFactory, UserVerifier,
  rate limiting, worker supervision, logind resolution/unlock)
  relocated into the daemon as a subsystem on a dedicated GLib
  thread (`pthread_create`, own `GMainContext`, `GMainLoop`).
  `main()`/CLI/signal handlers removed; start/stop via
  `gnome_compat_start/stop`. System-bus connection is async with
  2 s retry; name ownership is async and *non-fatal* on loss
  (standalone exited; integrated logs and keeps login working).
- `src/daemon/GnomeCompatBridge.{h,cpp}` — thin Qt owner: starts/
  stops the subsystem, receives bridge events
  (`name-acquired/lost`, `channel-opened/closed`) via queued
  invocation on the Qt main thread. **Thread rule enforced by
  design: all channel/GDBus state is touched only on the GLib
  thread; the bridge callback (GLib thread) may only queue.**
- `DaemonApp` starts the bridge before `SeatManager::initialize()`
  (name ownership precedes any session Shell probe) and stops it
  from `aboutToQuit`/destructor. **SDDM's existing `SignalHandler`
  remains the only signal owner** (sigaction+socketpair → quit);
  the subsystem installs no handlers. Skipped under `--test-mode`.
- Worker: daemon binary re-executes itself as `--gnome-worker`
  (dispatched in `main()` before Qt setup); same socketpair
  framing/PAM sequence/PDEATHSIG hardening as standalone.

### 29.2 Integration bugs found (would have been production bugs)

1. **GDBusServer dispatch context.** Accepted private connections
   dispatch on the *default* main context, which the Qt main thread
   also iterates — verifier/conversation dispatch landed on the Qt
   thread while Manager dispatch ran on the GLib thread; concurrent
   channel-state access double-closed channels (evidence:
   per-thread THREADCHECK tracing, `CALLER-RESULT_OK` firing after
   `CALLER-REPLACE`). Fix: manual `GSocketListener` accept +
   `g_dbus_connection_new` created on the GLib thread (context =
   thread-default there), plus explicit `g_source_attach(ctx)` for
   every io/child-watch/timeout source. Bonus: bind→chown/chmod
   fail-closed now happens *before* `listen()`.
2. **`g_source_remove()` searches only the default context.** With
   explicit attachment, removed-by-ID silently failed; stale
   sources fired on freed conversations (heap corruption in tests).
   Fix: `GSource*` fields + `g_source_destroy`, with callbacks
   NULLing their own source (timeout/child-watch auto-removal).
3. **Registration race.** Async connection dispatch could beat the
   ready callback (`Object does not exist` for a fast client).
   Fix: `DELAY_MESSAGE_PROCESSING` — register objects in the ready
   callback, then `g_dbus_connection_start_message_processing()`.
4. **MT fork safety.** `execl` between fork and exec in a
   multi-threaded process can deadlock on malloc locks; child now
   uses only async-signal-safe calls + raw `execve` syscall with
   stack argv (SIGPIPE ignore moved into the worker entry). Also
   fixed a latent child fd-ordering bug (if `sv[0]==WORKER_FD`,
   dup2-then-close would close the worker socket) — present but
   unreachable in the standalone's fd layout; fixed in the port,
   standalone left untouched.

### 29.3 Validation (all actually run)

- **Host protocol suite vs integrated subsystem** (test binary =
  production bridge + subsystem C code, `COMPAT_TESTING` worker):
  **74/74 twice** (73 standalone checks adapted + bridge
  name-acquired/channel-opened-on-main-thread checks; cross-UID
  `doas` check skipped in VM). Zero GLib source-removal/waitid
  warnings in final runs.
- **Standalone suite re-check on host: 73/73** (fallback intact).
- **VM matrix against the integrated daemon** (direct cmake build
  installed in VM; standalone service disabled):
  lock→wrong password rejected (PAM failure logged by daemon
  process)→correct unlock ✓; expired-password forced-change flow
  ✓ (journal `account: expired password`, new password then works
  for SSH, restored after); greeter renders (maldives QML) and
  greeter password login ✓; Esc-cancel with live worker
  (`/usr/bin/sddm --gnome-worker …` observed) then unlock ✓;
  15 s conversation-timeout drop-in (deadline kill logged, Shell
  re-begins, unlock) ✓; locked account (`usermod -L`: unlock
  attempt rejected at auth stage, SSH denied; after timed
  `usermod -U` same password unlocks) ✓; daemon SIGKILL with live
  worker (worker dies via PDEATHSIG, systemd restarts daemon,
  logind session survives, Esc+password unlocks) ✓; clean SIGTERM
  stop (~125 ms, no workers, runtime dir empty of sockets) and
  start (autologin session resumes, lock cycle) ✓; no SELinux AVCs
  in the final configuration ✓.
  Two VM-harness artifacts were diagnosed and are *not* product
  bugs: direct `cmake --install` overwrote Fedora PAM files with
  upstream ones (restored from Stage-1 sources), and wrong
  `WAYLAND_SESSION_COMMAND` prefix in the first direct build
  (rebuilt with spec defines). The mock-built RPM is the
  supported install path.
- Mock RPM build with Patch1000 + PAM source: **success**
  (fedora-45-x86_64 mock chroot; main RPM 623K). Installed in the
  VM over the direct-built binaries (`rpm -Uvh --force
  --nosignature`): PAM file package-owned at
  `/etc/pam.d/sddm-gnome-unlock-password`, daemon owns the name,
  lock/unlock passes, no AVCs. **[VERIFIED]**

### 29.4 Differences from the standalone daemon

Same protocol/security/PAM logic; differences are lifecycle only:
name-lost no longer exits the process; runtime dir default
`/run/sddm-gnome-reauth` (env `COMPAT_RUNTIME_DIR` still honored);
manual listener instead of `GDBusServer` (context control, above);
explicit source attachment; signal handling owned by SDDM;
`LocalDisplayFactory` still via D-Bus `Seat.SwitchToGreeter`
(direct SeatManager bridging is a later-stage refinement, not
needed for correctness here); subsystem skipped under
`--test-mode`; config still internal defaults + env (G5).

### 29.5 Limitations / Stage 4 boundary

PAM reauthentication still runs in the re-exec'd worker, not in
`sddm-helper` (Stage 4). Single subsystem instance per process.
Bridge events are lifecycle notifications only; no Qt-side channel
state exists yet. Runtime dir is created by the subsystem (no
systemd `RuntimeDirectory=` change). Suspend/resume still
unverified (unchanged from earlier phases).

---

## Stage 4 — PAM Reauthentication via sddm-helper/Auth (audit first)

### 30.1 Audit findings (inspected before any implementation)

* **Concurrency:** `Auth::Private` registers each `Auth` object in a
  singleton socket server by sequential id (`SocketServer::helpers`
  map); every `Auth` spawns its own root `sddm-helper` QProcess which
  connects back by id. Multiple concurrent Auth objects are natively
  supported — the broker can mirror GLib conversations 1:1 with
  Auth objects.cross-contamination risk is in *prompt batching* (below),
  not in transport.
* **Check-only mode exists but is not reauth:** with no `--start`
  session path, `HelperApp::doAuth` authenticates, exchanges env via
  the AUTHENTICATED message, and exits SUCCESS without
  `openSession`. However `PamBackend::authenticate()` is login-shaped:
  flags=0 (no `PAM_DISALLOW_NULL_AUTHTOK`), strict `acctMgmt`
  (failure = auth failure; `NEW_AUTHTOK_REQD` → chauthtok and its
  result decides), no `pam_setcred(REINITIALIZE)`, and the PAM
  service is hardcoded (`sddm`/`sddm-greeter`/`sddm-autologin`) —
  the unlock service cannot be selected today.
* **Session side effects to suppress for reauth:** (a) both helper
  failure paths call `utmpLogin(...,false)` → btmp record — must be
  gated off (lock-screen failures are not login failures);
  (b) `openSession` (setcred ESTABLISH + `pam_open_session` + PAM_TTY/
  env injection) is already gated by session-path emptiness ✔;
  (c) success utmp write is inside the same gate ✔;
  (d) destructor `closeSession()` only warns when not open ✔;
  (e) `pam_end` runs from `PamHandle` destructor ✔ (no leak).
  logind session creation lives in the PAM *session* stack, only
  reached via `pam_open_session` — never opened in reauth mode ✔.
* **Prompt model mismatch (main design constraint):** helper
  `converse()` *predicts* batched requests — a single PAM prompt
  ("(current) UNIX password:") expands to a 3-prompt AuthRequest
  (current/new/repeat templates) which the daemon must answer in
  full before the helper returns the first response. UserVerifier
  is one-prompt-at-a-time. Broker must decompose: present AuthRequest
  prompts sequentially to GLib, collect answers, submit
  `AuthRequest::done()` when the batch is complete. Prompt text is
  the real PAM message (`findPrompt` substitutes it), `hidden`
  maps to `SecretInfoQuery` secret flag.
* **Cancellation/timeout:** `Auth::stop()` is *synchronous*
  (terminate + `waitForFinished(5000)` + kill) — calling it from the
  Qt main thread on a wedged helper would freeze the daemon. Needs
  a `stopAsync()` addition. Helper handles SIGTERM itself
  (SignalHandler → exit HELPER_OTHER_ERROR) — fast path is fine.
  Auth has no conversation timeout: the GLib deadline stays owner
  and drives broker cancellation.
* **Credentials:** answers live only in daemon/helper memory;
  `pam_setcred(REINITIALIZE)` effect is helper-process-local
  (except on-disk ccaches, same as the worker it replaces).
  Helper death (crash/kill) does not touch the user's existing
  logind session — reauth never opens one.
* **Error mapping:** Auth signals are coarse
  (`ERROR_AUTHENTICATION`/`ERROR_INTERNAL`, exit statuses).
  Broker mapping (preserving standalone semantics): broker-flagged
  cancel → ConversationStopped only; deadline-cancel →
  VerificationFailed+Stopped; `finished==SUCCESS` → complete;
  `finished==HELPER_OTHER_ERROR` (crash) → failure;
  `HELPER_AUTH_ERROR` + last error INTERNAL → ServiceUnavailable
  (pam_start failure — a documented minor difference from the
  worker's FAIL), otherwise failure.
* **Testability:** `Auth` spawns `$LIBEXEC_INSTALL_DIR/sddm-helper`
  (compile-time `Constants.h`). Integrated tests will compile the
  helper from fork sources with a stub `Constants.h` pointing at
  the test build dir, plus a `COMPAT_TESTING` fake backend in
  `PamBackend` (permit/deny/unavailable via the real converse
  plumbing) mirroring the worker's test modes. Production builds
  see none of it.

Design (implemented next): Auth gains `pamService` +
`reauthentication` properties and `stopAsync()`; helper gains
`--reauth`/`--pam-service`, reauth branch in `PamBackend`
(DISALLOW_NULL, acct override incl. ignored chauthtok result —
exact worker/GDM semantics — setcred REINITIALIZE ignored-result),
`PamHandle::acctMgmtReauth()`, utmp-failure gating; broker in
`GnomeCompatBridge` owns Auth objects by token (Qt thread),
GLib conversations/plugins unchanged above the bridge.

### 30.2 Implementation and validation

Implemented as fork Patch1001 (`1001-helper-reauth.patch`) on top of
Patch1000; standalone daemon untouched (still 73/73 on host).

- **Auth** gains `pamService`/`reauthentication` properties and
  `stopAsync()` (terminate now, kill at 5 s — the synchronous
  `stop()` would freeze the Qt main thread on a wedged helper);
  `AuthRequest` gains a generation counter (the object is reused
  across converse calls; the broker needs batch-boundary detection).
- **sddm-helper** gains `--reauth`/`--pam-service` (defense in depth:
  reauth + session path together is refused), `Backend::
  setReauthentication`, and `PamBackend` reauth semantics exactly
  mirroring the worker/GDM: `pam_authenticate(PAM_DISALLOW_NULL_AUTHTOK)`
  → `pam_acct_mgmt` with forced-change attempt on
  `PAM_NEW_AUTHTOK_REQD` and unconditional override (chauthtok
  result ignored) → `pam_setcred(PAM_REINITIALIZE_CRED)` (result
  ignored). `pam_open_session` is never reached (no session path);
  both btmp failure writes are gated off in reauth mode;
  `pam_end` runs from the `PamHandle` destructor as before.
- **Broker** (`GnomeCompatBridge`): one `Auth` per conversation
  token (Qt thread), batched AuthRequests decomposed into
  UserVerifier's one-at-a-time prompts (answers collected, then
  `done()`), info/problem relay, completion mapping
  (success→OK; crash/other→FAIL; AUTH_ERROR+INTERNAL→UNAVAIL —
  pam_start failure is UNAVAIL here vs FAIL in the worker, a
  documented minor difference; broker-cancelled→CANCELLED).
  `ConversationStarted` is emitted on first prompt/info.
- **GLib side**: worker socketpair machinery replaced by
  token-based broker conversations; cancel/deadline/report-error
  detach synchronously (standalone-identical terminal signals),
  late broker completions for detached tokens are dropped.
  `--gnome-worker`, `gnome-worker.c` and `gnome-protocol.h` are
  removed from the fork (standalone repo copies untouched).

Bugs found by the integrated suite during bring-up (all fixed):
broker killed the helper on the empty prompt list that follows a
completed request batch; `QProcess::processEnvironment()` on Qt6
does not inherit the parent env, so the test-mode selector never
reached the helper (fixed with a COMPAT_TESTING-only passthrough
in `Auth::start`); helper termination after cancel can linger up
to the 5 s kill bound when the helper is blocked in a synchronous
socket read (conversation already detached; suite polls with that
bound in integrated mode only). A previous-stage `concurrent.py`
stdlib-shadowing fork bomb in the *spike harness* (Stage 2) is
documented in §28/§29 records and not repeated here.

Validation: integrated suite **74/74 twice** in VM against the
broker+test-helper (incl. bridge main-thread checks, staggered
rate-limit expiry, socket-perm fail-closed, kill-9 cleanup);
standalone suite **73/73** re-check on host. VM system matrix
against the integrated daemon+helper: lock/wrong/correct ✓;
expired-password flow ✓ (`account: expired` → prompts relayed →
unlock, new password works for SSH); locked account rejected at
auth stage then works after unlock ✓; Esc-cancel ✓; 15 s
conversation timeout (deadline log, Shell re-begin, unlock) ✓;
helper SIGKILL mid-conversation (clean failure, daemon alive,
retry unlocks) ✓; daemon SIGKILL with live reauth helper (helper
exits on socket EOF, systemd restarts daemon, logind session
survives, unlock after Esc reset) ✓; SIGTERM stop ~125 ms with
empty runtime dir, restart resumes session ✓; greeter login ✓.
Session side-effect regression evidence: during a live reauth
conversation exactly one seat0 session exists, helper cmdline is
`sddm-helper --reauth --pam-service sddm-gnome-unlock-password`,
no `USER_START`/`pam_open_session` for the unlock service in
journal, and `/var/log/btmp` size+mtime unchanged across failed
reauth attempts. Mock RPM (Patch1000+1001): **build success**;
installed in VM, lock cycle passes, no AVCs.

---

## Stage 5 — GNOME Switch-User / Transient-Display Integration

### 31.1 Audit findings (inspected before implementation)

**GNOME/libgdm side (verified in gdm + gnome-shell clones):**
`gdm_goto_login_session` (common/gdm-common.c) first scans logind
for an existing LoginWindow (greeter-class) session on the caller's
seat and activates it via `ActivateSessionOnSeat`; only when none
exists *and the seat is seat0* does it call
`LocalDisplayFactory.CreateTransientDisplay`, discarding the
returned object path except for a debug log. GDM's factory always
creates the display on seat0 (`seat-id: seat0` in
`gdm_local_display_factory_create_display`) and returns a real
Display object. Minimum surface GNOME actually requires:
exactly-one greeter session per seat gets created/activated,
identified through logind; the factory path value itself is
cosmetic to Shell. Switch-back is not a factory call: the greeter
user list returns the user to their existing session (GDM
reactivates it after reauth).

**SDDM side (verified in fork tree):**
`SeatManager::switchToGreeter` unconditionally calls
`Seat::createDisplay` — a *new* greeter Display (new VT via
`fetchAvailableVt`/`setUpNewVt`) every call, with **no dedup**.
The current compat factory therefore spawns duplicate greeters
on repeated/concurrent requests. `Display` lifecycle already
contains the hard parts Stage 5 needs: per-display VT allocation
(`VirtualTerminal::setUpNewVt` VT_OPENQRY, `jumpToVt` with
VT_AUTO), greeter→session transition on the same Display object
(session gets a fresh VT when the greeter is running), teardown in
`Seat::displayStopped` (remove display; jump to last display's VT
or the reused session's VT; create a fresh greeter when none
remain), display-server failure fallback (remove + X11-user
retry), and — critically — **session reuse**: with
`Users.ReuseSession` (default true) `startAuth` detects an
existing online logind session owned by service `sddm` for the
user, authenticates check-only, then `UnlockSession` +
`ActivateSession` reactivates it instead of starting a new one.
Switch-back therefore already works through the greeter *today*;
what is missing is (a) dedup at the factory layer, (b) direct
in-process SeatManager use instead of the cross-process
`Seat.SwitchToGreeter` D-Bus call, (c) honest per-seat targeting
with no silent seat0 fallback (SeatManager already tracks seats
from logind CanGraphical), and (d) real Display objects.

**Current compat factory gaps:** returns synthetic
`/org/gnome/DisplayManager/Displays/0` always; creates duplicate
greeter displays on repeat calls; `DestroyUserDisplay` is a no-op
success; `CreateUserDisplay` ignores the user (autologin semantics
of GDM not implemented — Shell never calls it, verified by
producer-side audit: only `CreateTransientDisplay` is used by
libgdm's goto-login path).

### 31.2 Design (minimum correct surface)

- **Bridge:** factory requests become async token operations
  (GLib thread) → queued Qt slot `createTransientDisplay(token, seat)`
  → `SeatManager::ensureGreeterDisplay(seat)` (new API: returns the
  existing greeter-running display or creates exactly one; missing
  seat = failure, never seat0 fallback) → parked
  `GDBusMethodInvocation`s replied from `deliver_display_result`.
  Concurrent calls for the same seat share one token/creation
  (GLib-side pending map + 10 s timeout).
- **Display objects:** register a minimal
  `org.gnome.DisplayManager.Display` (+ empty `LocalDisplay`)
  object per greeter display at
  `/org/gnome/DisplayManager/Displays/<seat>-<vt>` (GetId/GetSeatId/
  IsLocal=true/IsInitial=false; session id empty — documented),
  replaced per seat and unregistered at subsystem stop.
- `CreateUserDisplay`: same ensure-greeter flow after existing
  uid validation (autologin-user semantics explicitly not
  implemented; documented). `DestroyUserDisplay`: remains a
  validated no-op success (destroying a live greeter mid-auth is
  unsafe; Shell never calls it).
- No explicit VT jump on creation (parity with upstream
  `switchToGreeter`: the new weston greeter display server takes
  its VT on start); teardown/switch-back VT movement remains the
  existing `displayStopped` machinery.
- Known limits going in: daemon restart leaves the pre-restart
  greeter logind session running but untracked (upstream SDDM
  restart behavior generally); multi-seat beyond seat0 validated
  by code path + single-seat VM only; VT_OPENQRY failure path
  code-inspected only.

### 31.2 Implementation and two-user validation

Implemented in Patch1001 (regenerated as the combined Stage 4+5
patch, sha256 `0c9cc31b…`; stack Patch1000+1001 applies cleanly on
pristine+Fedora and reproduces the dev tree byte-identically):

- `Seat::greeterDisplay()`/`SeatManager::ensureGreeterDisplay()`
  (dedup with explicit `VirtualTerminal::jumpToVt` on the dedup-hit
  path — libgdm's own logind activation silently no-ops in our VM
  attempts and the factory must guarantee the greeter ends up in
  front), `SeatManager::seat()` lookup with **no seat0 fallback**
  (unknown seat = factory failure).
- GLib factory is async: per-seat in-flight dedup (concurrent calls
  share one bridge creation), 10 s timeout, real Display stub
  objects (`GetId/GetSeatId/GetSessionId/IsInitial/
  GetRemoteHostname/IsLocal`; seat0_\<vt\> paths — hyphens are
  invalid in D-Bus object paths, caught by the suite), replaced
  per seat and unregistered at stop. `CreateUserDisplay` reuses
  the ensure flow after uid validation (autologin-user semantics
  not implemented — Shell never calls it); `DestroyUserDisplay`
  remains a validated no-op.

VM two-user matrix (direct-built daemon, then mock-RPM daemon):
sakib session locked → libgdm `goto_login_session_sync` from
inside the graphical session (systemd-run scope in the session
slice — the authentic Shell code path) creates greeter on a new
VT while sakib's session stays locked/online ✓; wrong password
at greeter rejected, retry with correct user2 password logs in
(second Wayland session on its own VT, both sessions
independently identifiable, two gnome-shell processes) ✓;
switch back via a second goto + greeter login as sakib reactivates
the *same* logind session (id preserved, unlocked via SDDM
ReuseSession) ✓; Esc/VT-switch cancel keeps sakib usable and
retains the greeter for dedup reuse (next goto activates the same
greeter session, no duplicate) ✓; three *concurrent* direct
`CreateTransientDisplay` calls return the same path with exactly
one greeter ✓; user2 logout leaves sakib session intact/front ✓;
greeter-qt6+weston SIGKILL: display removed, sakib intact, next
goto creates a fresh greeter ✓ (killing only the greeter helper
leaves weston+greeter orphaned but functional — recorded);
daemon SIGKILL during switch: helper/greeter session ends with
the daemon, systemd restarts it, fresh greeter appears, sakib
session survives, recovery via greeter login or VT switch ✓;
broken compositor command: upstream respawn loop, sakib session
intact throughout ✓ (pre-existing upstream behavior).
**Daemon-restart reuse limitation (upstream, not Stage 5):** a
session created via `sddm-autologin` has logind service
`sddm-autologin`, which SDDM's reuse check (service == `sddm`)
does not match, so greeter login after a daemon restart starts a
*new* session attempt (which then fails against the running user
manager) instead of reactivating the old one; VT-switch to the
old session recovers. Documented, not introduced by Stage 5.

Mock RPM (Patch1000+1001): **build success**; installed in VM,
factory-create greeter + lock cycle verified, no AVCs. Multi-seat
beyond seat0: code paths are seat-parameterized with no seat0
fallback; physical multi-seat remains **[UNVERIFIED]** (VM has
seat0 only). VT_OPENQRY allocation-failure path code-inspected
only. Integrated suite: **74/74** (incl. factory dedup path via
fake Seat override in the test host).
