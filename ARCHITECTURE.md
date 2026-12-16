# Architecture Audit — Toward First-Class GNOME Support in an SDDM Fork

**Status: AUDIT ONLY. No implementation is authorized until this report is
reviewed and approved.** No working code was changed for this document.

**Project identity (as directed):** we fork **SDDM** and adopt the
GDM GNOME-integration functionality GNOME actually depends on, implemented
in SDDM's architecture. We are not forking GDM, GNOME Shell, Mutter, or
logind, and not building a patch collection. SDDM remains the foundation:
it owns display-manager duties, the greeter, session management, and
authentication. The standalone `sddm-gnome-compat` daemon was a development
vehicle to prove the protocol; §5–§7 assess moving its responsibilities
into SDDM itself.

Date: 2026-12-16. Evidence tags: **[VERIFIED]** = inspected in source at
audit time or demonstrated by a passing test/VM run; **[LIKELY]** =
well-supported inference not directly demonstrated; **[UNVERIFIED]** =
open question requiring a spike or test.

Sources inspected for this audit (fresh, not carried-over summaries):
this repository at `6a321c4`; upstream SDDM clone
(`/tmp/opencode/sddm-gnome-audit/sddm`, snapshot `d0937bc`, in-tree version
0.21.0, Qt5 default with `BUILD_WITH_QT6` option; host Fedora package is
`sddm-0.21.0-16.fc45` **[VERIFIED `rpm -q`]**); GDM clone (post-51.2
snapshot); GNOME Shell clone. Prior findings in `RESEARCH.md` §§1–28 were
used only as pointers to re-verify against source.

---

## 1. What we currently have

A single-purpose C/GLib program, built by a plain `Makefile` (not CMake):

| Component | Size / notes |
|---|---|
| `src/main.c` | 1,817 lines — daemon: system-bus Manager/LocalDisplayFactory, per-channel private GDBusServer + UserVerifier, logind session resolution/validation, rate limiting, worker supervision |
| `src/worker.c` | 244 lines — fork-per-conversation PAM worker (`--worker` mode of the same binary), plus compile-time non-root test mode |
| `src/compat.h` | 185 lines — socketpair framing + pidfd/starttime helpers |
| `packaging/` | systemd unit (`Type=dbus`, `Before=display-manager.service`, `Conflicts=gdm.service`), narrow D-Bus policy, two PAM services (`sddm-gnome-unlock-password`, `-fingerprint` deny-only), GPL-2.0-only RPM spec |
| `tests/` | 73-check protocol/security suite vs fake logind (`test_protocol.py`, `fake_logind.py`), libgdm spec probe (`protocol_probe.py`) |
| CI | `.github/workflows/build.yml` — Fedora 45 container: warning-free build, probe, suite as non-root; green on `6a321c4` **[VERIFIED]** |

Demonstrated capability (Phases 3–4.1, VM + host tests): GNOME lock screen
under stock SDDM with password unlock, wrong-password rejection via real
PAM, expired-password forced-change flow, locked-account rejection,
idle auto-lock, cancel/timeout cleanup, kill-9 worker cleanup
(`PR_SET_PDEATHSIG` + pre-fork PID capture + `getppid()` check), per-UID
cross-channel failure window, channel-creation limiter, owner-only
fail-closed private sockets with pid/uid/starttime observer validation,
RPM install/upgrade/uninstall, GDM rollback, SELinux `xdm_t` operation
with zero AVCs (file context applied manually — no policy subpackage yet).

Explicitly **not** present: fingerprint/smartcard mechanisms (password
only; others return `ServiceUnavailable`), homed users, true multi-user
switch (factory is approximated via `Seat.SwitchToGreeter`, single-seat
only), suspend/resume verification (blocked by VM GPU, carried over from
Phase 3), mock-built RPM, SELinux policy subpackage. The physical host
runs stock Fedora SDDM as display manager with **no compat code installed**
— there is as yet no SDDM fork; "our SDDM" today means stock SDDM plus this
external daemon developed against it in a VM.

## 2. Responsibilities that belong to SDDM (upstream, inspected)

SDDM is a C++/Qt program (`Qt Core/DBus/Network/Qml`): root daemon `sddm`,
greeter `sddm-greeter`, privileged helper `sddm-helper`, plus
`sddm-helper-start-wayland` / `-x11user` session-display helpers. **[VERIFIED
`src/{daemon,greeter,helper,auth}` + CMakeLists]**

- **Seat/display lifecycle** (`src/daemon/{SeatManager,Seat,Display,
  DisplayServer,WaylandDisplayServer,Xorg*}`): creates displays per seat,
  starts/stops display servers (Weston for the greeter by default,
  Xorg/Xephyr variants), VT allocation/switching (`VirtualTerminal`).
- **Greeter ownership** (`Greeter.cpp` spawns `sddm-greeter` as a
  `QProcess`): the greeter is a QML app talking to the daemon over a
  **local-socket protocol** (`SocketServer`, `src/common/Messages.h`:
  `GreeterMessages::{Connect,Login,PowerOff,…}` →
  `DaemonMessages::{LoginSucceeded,LoginFailed,…}`), *not* D-Bus. Greeter
  theming/models/keyboard live in `src/greeter/` and must be preserved
  untouched by this project.
- **Login authentication orchestration** (`Display::startAuth` →
  `Auth` in `src/auth/`, compiled into both daemon and helper): daemon
  spawns `sddm-helper` (root) which connects back over a local socket
  with a numeric id (`AuthMessages.h`: HELLO/ERROR/INFO/AUTHENTICATED/
  REQUEST…). Helper `PamBackend`/`PamHandle` do `pam_start` with service
  `sddm` / `sddm-greeter` / `sddm-autologin`, then `pam_authenticate`,
  `pam_acct_mgmt` (with `pam_chauthtok(PAM_CHANGE_EXPIRED_AUTHTOK)` on
  `PAM_NEW_AUTHTOK_REQD`), and — only when launching a session —
  `pam_setcred(PAM_ESTABLISH_CRED)` + `pam_open_session`, utmp logging,
  and exec of the session as the user (`UserSession` drops privileges).
  A **check-only mode already exists**: with no `--start` session path the
  helper authenticates and exits success without opening a session
  (`HelperApp::doAuth`). **[VERIFIED]**
- **Prompt abstraction**: helper-side `PamBackend::detectPrompt()` regex-
  classifies PAM messages into typed `AuthPrompt`s (`LOGIN_PASSWORD`,
  `CHANGE_CURRENT/NEW/REPEAT`, …) relayed to the greeter as `AuthRequest`.
  The prompt's message text and secret flag travel with it.
- **freedesktop D-Bus API** (`data/interfaces/org.freedesktop.DisplayManager{,.Seat,.Session}.xml`
  → `qt_add_dbus_adaptor`): daemon owns `org.freedesktop.DisplayManager`
  on the system bus (session bus under `--test-mode`). `Seat.SwitchToGreeter`
  is implemented; `Seat.SwitchToUser`, `Seat.SwitchToGuest`, `Seat.Lock`,
  `Session.Lock` are **TODO stubs** in upstream. **[VERIFIED
  `DisplayManager.cpp:151-197`]**
- **Power/session plumbing**: logind proxies (login1 XML imported for
  typed proxies), autologin, seat management signals.

## 3. Responsibilities handled today by the external daemon (inspected)

- **Name ownership & ordering**: owns `org.gnome.DisplayManager`
  (`g_bus_own_name…DO_NOT_QUEUE`, fail-closed if GDM owns it); unit carries
  `Before=display-manager.service` because Shell probes `canLock()` once
  at startup — losing that race permanently disables the lock screen for
  the session. This race is an artifact of separateness, not a protocol
  requirement.
- **`org.gnome.DisplayManager.Manager`**: `Version="3.6.0"`,
  `RegisterSession`/`RegisterDisplay` no-ops, `OpenSession` denied,
  `OpenReauthenticationChannel` — peer pid/uid vs username-uid binding,
  logind session resolution (`ListSessionsEx` primary), pidfd+starttime
  capture, rate limits, then a private `GDBusServer` socket (0600,
  fail-closed on chown/chmod failure) with a strict auth observer
  (peer-pid == captured pid, uid match, starttime match).
- **`UserVerifier` (+ ChoiceList/CustomJSON stub objects)** on the private
  bus: service allowlist, per-UID cross-channel PAM failure window
  (default 5/120 s) checked *before* PAM, fork-per-conversation workers
  over a framed socketpair, signal relay, cancel/deadline (150 s)
  synchronous cleanup, and on success an async logind
  `UnlockSession(captured_id)` — the load-bearing second unlock step.
- **PAM worker** (`--worker`, same binary, PDEATHSIG-hardened):
  `pam_start(sddm-gnome-unlock-password)` → authenticate
  (`PAM_DISALLOW_NULL_AUTHTOK`) → acct (reauth override; expired →
  `pam_chauthtok(PAM_CHANGE_EXPIRED_AUTHTOK)` with prompt relay) →
  `pam_setcred(PAM_REINITIALIZE_CRED)`; never `pam_open_session`.
- **`LocalDisplayFactory`**: `CreateTransientDisplay`/`CreateUserDisplay`/
  `DestroyUserDisplay` approximated by calling SDDM
  `Seat.SwitchToGreeter` and returning a synthetic display path.
- **Own packaging footprint**: unit, D-Bus policy file, PAM services,
  `/run/sddm-gnome-compat` runtime dir (0711, stale-socket cleanup).

## 4. What GNOME actually requires (verified against Shell/libgdm)

**Required for the lock screen to exist and work (password MVP):**

1. `org.gnome.DisplayManager.Manager.Version` ≥ 3.5.91, probed once at
   Shell startup (`gnome-shell js/misc/loginManager.js:38-54` `canLock()`;
   `js/ui/main.js:236` creates `ScreenShield` only if true;
   `systemActions.js` gates the Lock action). The name must be owned
   before the first session's Shell starts. **[VERIFIED]**
2. `Manager.OpenReauthenticationChannel(username) → private address`
   (libgdm `gdm-client.c`; Shell `js/ui/unlockDialog.js` constructs
   `Gdm.Client`, `js/gdm/userVerifier.js` drives verification).
   **[VERIFIED]**
3. `UserVerifier` on that private connection: `BeginVerificationForUser`,
   `AnswerQuery`, `Cancel`; signals `ConversationStarted`,
   `SecretInfoQuery`/`InfoQuery`, `VerificationComplete`,
   `VerificationFailed`, `ConversationStopped`, `ServiceUnavailable`;
   extension negotiation (`EnableExtensions` with ChoiceList/CustomJSON
   interface names — `unlockDialog.js:658-666`). **[VERIFIED]**
4. On success, unlock completion via logind: Shell deactivates the shield
   on the logind unlock path and sets `LockedHint` itself
   (`js/ui/screenShield.js:180` `SetLockedHintAsync`). **[VERIFIED]**
5. `RegisterSession`/`RegisterDisplay` are *called* by Shell
   (`main.js:319,371`) but `UNKNOWN_METHOD` errors are explicitly
   tolerated (“GDM too old?”) — no-ops suffice, absence is survivable.
   **[VERIFIED]**
6. Switch-user: `Gdm.goto_login_session_sync()` (`unlockDialog.js:1134`,
   `systemActions.js:478`) → libgdm `common/gdm-common.c:595` →
   `LocalDisplayFactory.CreateTransientDisplay` (`gdm-common.c:350`),
   expecting a display object path back. Current SwitchToGreeter
   approximation works single-seat; multi-user end-to-end is
   **[UNVERIFIED]**.

**Present in GDM but not required by our target (defer or omit):**
`Manager.OpenSession` (GDM-greeter session-launch path; SDDM's greeter
bypasses it via its own Auth path), `RemoteDisplayFactory` (remote-login
display creation), `UserVerifier.Greeter` + `WorkerManager` interfaces in
`gdm-session.xml` (greeter-internal; SDDM greeter uses its local-socket
protocol), fingerprint/smartcard ChoiceList mechanisms, Display-object
introspection methods (`GetId/GetSeatId/…` in `gdm-display.xml` — Shell's
switch-user caller consumes only the path **[LIKELY]**).

**Boundary (not ours to implement):** logind (sessions, `LockedHint`,
power), AccountsService (user metadata), `org.gnome.ScreenSaver` (owned
by Shell itself on the session bus), gnome-session/settings-daemon (pure
clients). The fork must not duplicate these.

## 5. What can be integrated directly into SDDM

| Responsibility | Natural SDDM home | Mechanism | Difficulty |
|---|---|---|---|
| Own `org.gnome.DisplayManager` + Manager object | `src/daemon/DisplayManager.{h,cpp}` sibling classes | New `org.gnome.DisplayManager.Manager.xml` → `qt_add_dbus_adaptor`; same `QDBusConnection::systemBus()` registering a second service name — same process may own both names | Low–Med |
| `RegisterSession/RegisterDisplay` no-ops, `OpenSession` deny | same | adaptor methods | Low |
| `LocalDisplayFactory` | daemon, via `SeatManager` | Proper long-term form: `Seat::createDisplay()` + greeter switch instead of today's cross-process `SwitchToGreeter` call; real Display objects | Medium |
| Channel-open validation (peer creds, username↔uid, logind session resolve, pidfd/starttime) | daemon | QtDBus sender lookup via `org.freedesktop.DBus` `GetConnectionUnixProcessID`; login1 typed proxies already imported (`LogindDBusTypes`) | Medium |
| Private channel server + UserVerifier objects | daemon (process), *implementation route TBD — see §5.1* | Needs per-connection peer validation at current strength (pid+uid+starttime, 0600 fail-closed) | **High (spike-gated)** |
| PAM reauthentication transaction | `sddm-helper` new mode via `src/auth` framework | Extend check-only mode: configurable PAM service, `PAM_DISALLOW_NULL_AUTHTOK`, acct-override-except-expired→chauthtok, `pam_setcred(PAM_REINITIALIZE_CRED)`, **no** open_session/utmp-btmp side effects; `AuthPrompt` (message+secret+type) maps to `SecretInfoQuery` relay | Med–High |
| Rate limits, timeouts, channel registry | daemon state | Port logic/constants from current daemon | Low–Med |
| logind `UnlockSession` | daemon | existing login1 proxy classes, async call (already the current async pattern) | Low |
| D-Bus policy | `data/org.freedesktop.DisplayManager.conf` sibling/merge | SDDM already ships `data/org.freedesktop.DisplayManager.conf`; add gnome-name rules there or as a second installed file | Low |
| PAM service files | fork packaging (`data/pam.d`-equivalent install rules) | ship `sddm-gnome-unlock-password` alongside upstream `sddm*` services | Low |
| systemd integration | `services/sddm.service.in` | delete compat unit at end state; add `RuntimeDirectory=` for channel sockets if needed; ordering race disappears structurally (name owned by daemon before any seat/greeter starts — `DaemonApp` constructs `DisplayManager` first) **[VERIFIED order]** | Low |

### 5.1 The one genuinely hard piece: the private channel server

GDBus gives us, today: a listening unix socket with a generated GUID,
an `authorize-authenticated-peer` observer receiving the underlying
`GIOStream` (→ peer pid/uid/starttime checks), and per-connection
object registration. **Whether QtDBus offers an equivalent with the same
peer-validation strength is [UNVERIFIED]** — this is the Stage-2 spike
gate. Options if QtDBus falls short, in preference order:

1. **QtDBus-native** server + socket-level peer checks at accept time
   (feasible only if connection/stream handles expose credentials).
2. **Embedded GLib**: link Gio, run the *existing* channel/UserVerifier
   code on a dedicated `GMainContext` thread inside the daemon, bridging
   to Qt objects via queued invocation. Reuses all proven framing/
   observer/PAM-worker logic verbatim; costs a second event loop in one
   process (thread affinity, shutdown, signal handling to engineer).
3. **Daemon-spawned internal helper process** (transitional only): daemon
   execs the still-separate compat binary as a supervised child. Removes
   the systemd ordering race and separate packaging, but keeps process
   separation — a migration step, not the end state.

## 6. What genuinely needs to remain separate

- **The PAM conversation process.** Blocking PAM with interactive prompt
  round-trips must stay out of the daemon's event loop, crash-contained,
  under PDEATHSIG-style supervision. This already has a home: `sddm-helper`
  is root-spawned per authentication and the daemon's `Auth` framework
  multiplexes it by id and kills it on stop. “Separate” here means
  *internal helper process*, exactly like today's login auth — not a
  standalone product or service.
- **The greeter process** (already separate; untouched).
- **User session / display-server processes** (already separate; untouched).
- **Nothing else.** The Manager object, channel server, and UserVerifier
  can and should live in the daemon process (route per §5.1 spike).
  A permanent external daemon is *not* architecturally necessary; it is
  only the migration starting point. A future fingerprint mechanism would
  likewise be a helper auth backend, not a new daemon.

## 7. Staged migration plan (each stage independently revertible)

- **Stage 0 — Current state (complete).** Standalone daemon proves
  protocol + security + PAM behavior. The 73-check suite + VM matrix are
  the executable specification; freeze behavior before moving anything.
- **Stage 1 — Fork scaffolding, zero behavior change.** Fork SDDM at a
  pinned base — **decision G1: Fedora SRPM base (`0.21.0-16.fc45` sources
  + Fedora patches, recommended for packaging continuity) vs upstream
  snapshot**. Build unmodified in mock; package as the replacement
  `sddm` (**decision G3: same package name vs fork name with
  Provides/Conflicts** — affects rollback). Bundle current compat daemon
  unchanged as transitional component. *Exit:* unmodified-fork greeter/
  login identical on VM; compat lock works against fork-built SDDM.
  *Rollback:* reinstall stock package.
- **Stage 2 — Spike + system-bus integration.** Spike §5.1 (QtDBus
  private-server peer validation) → **decision G2** (QtDBus-native vs
  embedded GLib vs spawned helper). Land Manager + LocalDisplayFactory
  adaptors in the daemon. *Exit:* adapted protocol suite (daemon
  `--test-mode` session-bus mode already exists upstream) passes
  Manager/factory checks; VM lock still works.
- **Stage 3 — Channel/UserVerifier into daemon process.** Relocate
  private servers + verifier per G2; retire compat unit and binary from
  the runtime path; merge D-Bus policy; `RuntimeDirectory` on sddm unit.
  *Exit:* full suite + VM matrix (lock/wrong/expired/locked/cancel/
  timeout/kill-9/restart-while-locked); name ownership before first
  greeter is structural — delete the `Before=` workaround and prove it.
- **Stage 4 — PAM reauth into `sddm-helper`/`Auth`.** New helper mode per
  §5; retire `--worker` exec path (kept one release behind a build flag
  for A/B). *Exit:* VM expired/locked/multi-prompt chauthtok flows;
  prompt-relay fidelity tests; audit (no session/utmp leakage) review.
- **Stage 5 — Switch-user semantics.** Real transient displays via
  SeatManager/VT allocation, real Display objects/properties,
  `DestroyUserDisplay`; keep Register* no-ops documented. *Exit:*
  two-user VM switch end-to-end (closes today's approximation gap).
- **Stage 6 — Hardening & packaging parity.** Config surface decision
  (**G5**: keep constants vs `sddm.conf` section), SELinux policy
  subpackage (`xdm_t` contexts shipped), mock build, upstream tests
  (`test/`: Configuration/Session/QMLThemeConfig **[VERIFIED sparse]**)
  + our suite in CI, bare-metal suspend/resume validation, rollback =
  stock `sddm` package reinstall rehearsed.

Fingerprint (mechanism selection in lock dialog), remote displays, and
greeter-side `UserVerifier.Greeter` are **non-goals** until a separate
decision after Stage 6. No stage modifies GNOME Shell, Mutter, or logind;
no stage touches the greeter or its theming.

## 8. Risks, dependencies, licensing

**Technical.** (a) §5.1 spike may fail → fallback embedded-GLib adds a GLib
dependency and dual-event-loop complexity to the daemon **[LIKELY
manageable, unproven]**. (b) `PamBackend::detectPrompt()` is regex-based
and lossy vs our raw prompt relay — reauth must preserve raw message
text through `AuthPrompt`; multi-round chauthtok flows need care
**[LIKELY feasible]**. (c) Helper side effects (utmp/btmp writes in
`HelperApp::doAuth`, session-env exchange) must be mode-gated or lock
attempts pollute login accounting **[VERIFIED risk in code]**. (d) Blast
radius: verifier bugs now crash the daemon that also owns login —
mitigated because daemon death is already fatal to the DM session, and
SDDM unit already uses `Restart=always`. (e) Peer-validation downgrade
risk if the QtDBus route is chosen casually — acceptance bar is the
existing cross-pid/cross-uid/root race tests passing unchanged.

**Maintenance.** Upstream SDDM is a long-cycle 0.21 tree with an in-flight
Qt6 transition (`BUILD_WITH_QT6`); a fork must keep its diff surface
small (new files > edits to core) or rebasing costs explode. Fedora-base
vs upstream-base (G1) trades Fedora-patch continuity against upstream
drift.

**Dependencies.** Qt6 on Fedora (upstream defaults Qt5 — fork must build
the Qt6 configuration **[VERIFIED option exists]**); GLib/Gio only if the
embedding route (G2) is chosen; PAM; logind proxies already in-tree.

**Licensing.** The SDDM tree is mixed: daemon/helper **programs GPL-2.0+**,
the `src/auth` **library LGPL-2.1** (headers **[VERIFIED]**). GDM's
`COPYING` is the GPLv2 text; per-file license grants were not audited
here and **must be audited before any code is copied** from GDM into
either part of SDDM (especially into the LGPL auth library). This repo's
compat code is GPL-2.0-only (spec `License:` **[VERIFIED]**) — harmonizing
that grant (e.g. to GPL-2.0-or-later, by the copyright holder) is
**decision G4** for legal review; this audit is not legal advice.
Recommended posture regardless: keep implementing from protocol
specification/behavior (as the current daemon was), treat GDM source as
reference only, and record provenance per file in the fork.

**Regression.** Greeter/theming (untouched by design), login PAM flows
(helper changes must be mode-gated and A/B-tested), packaging identity
(G3 changes the rollback story — stock-package reinstall must be
rehearsed), SELinux domains for any new helper mode, and the still-open
suspend/resume unknown (independent of architecture, must be validated
on bare metal before any daily-host deployment).

## Open decisions requested

- **G1** Fork base: Fedora SRPM `0.21.0-16.fc45` (recommended) vs upstream snapshot.
- **G2** Channel-server route: decide *after* the Stage-2 spike (QtDBus-native / embedded GLib / spawned-helper transitional).
- **G3** Package identity: replace `sddm` vs distinct fork name with Provides/Conflicts.
- **G4** License harmonization of the compat code (legal review).
- **G5** Config surface for limits/timeouts: constants vs `sddm.conf` section.

Recommendation: approve **Stage 1 + the Stage-2 spike only**; re-review
this report's G1–G5 answers and spike results before Stage 3.
