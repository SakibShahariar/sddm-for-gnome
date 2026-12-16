# Stage 2 Spike — Private D-Bus Channel Server Feasibility

**Status: spike only. No production code migrated. G2 not decided.**
All prototypes are throwaway, live in `spike/`, were built and run only
in the disposable Fedora 45 VM (Qt 6 from Fedora repos), and are not
installed anywhere. The production compat daemon is unchanged.

Security bar (from `src/main.c` production behavior, must not weaken):
per-connection validation that peer **pid == captured caller pid**,
**uid matches**, and **/proc starttime matches** (anti-pid-reuse);
socket file owner-only (0600) fail-closed; no method reachable before
validation; wrong-pid and wrong-uid peers rejected.

## Option 1 — QtDBus-native (`spike/qt-native/`) [VERIFIED prototype]

`QDBusServer` + `newConnection` handler; in the handler,
`QDBusConnection::internalPointer()` → `DBusConnection*` (libdbus) →
`dbus_connection_get_unix_fd()` → `getsockopt(SO_PEERCRED)` for
pid/uid + `/proc/<pid>/stat` starttime; register the echo object only
on ACCEPT, disconnect otherwise.

Results (VM, Fedora Qt6):
- Legit client: `SO_PEERCRED pid/uid` and starttime all matched the
  announced identity → ACCEPT → `Ping` echo reply received. ✔
- Wrong-pid client: REJECT → disconnected before object registration;
  call failed with `Disconnected`. ✔
- `dbus_connection_get_unix_process_id()` / `_get_unix_user()` returned
  **FALSE** at `newConnection` time (libdbus credentials not populated
  for peer connections) — SO_PEERCRED on the fd is required instead.
- Object-registration race is real: the handler runs via the server
  event loop, so a fast client can call before registration
  (prototype client retries). Production libgdm would need this window
  closed or tolerated.

Costs/risks: `internalPointer()` is an **undocumented/internal API**
(verified to yield a usable `DBusConnection*` on Fedora's Qt6, but no
stability guarantee across Qt versions); validation happens *after*
the handshake (no auth-observer equivalent — mitigated by registering
nothing before validation); new direct build dependency on libdbus
headers; socket-permission hardening (0600 fail-closed) must be added
around `QDBusServer`'s default file mode.

## Option 2 — Embedded GLib/GDBus thread in the daemon (`spike/embedded-glib/`) [VERIFIED prototype]

Qt app with a `QThread` running its own `GMainContext` loop; inside it,
the production technique verbatim: `GDBusServer` + auth observer using
`GCredentials` (pid/uid) + `/proc` starttime; object registration in
the `new-connection` handler; events bridged to the Qt main thread via
queued `QMetaObject::invokeMethod` (**verified**: “Qt-main-thread:
accepted” printed from the slot).

Results (VM):
- Legit client: observer ACCEPT (pid/uid/starttime exact) → `Ping`
  echo reply, on the first call (no retry needed). ✔
- Wrong-pid client: REJECT **during the auth handshake** — the client
  connection itself fails before it is usable (strongest timing,
  identical to production). ✔
- Qt/GLib header friction is real: Qt's `signals` macro breaks GLib
  headers (`GDBusSignalInfo **signals`); GIO headers must be included
  first (or `QT_NO_KEYWORDS` discipline) in mixed TUs. Manageable, but
  it is a permanent tax on every mixed file.
- Server-side connections must be ref-held by the application
  (production code already does this via the Channel object; the spike
  initially lost connections until refed — a known, understood trap).
- Shutdown: the first spike iteration hung in `thread.wait()`
  (QThread started-slot pattern — see hardening results below).
  Final prototype uses a `std::thread` GLib worker, a sigwait watcher
  converting SIGTERM/SIGINT to a queued Qt quit, and
  `g_main_context_wakeup()` — clean exit verified repeatedly.

## Option 3 — Supervised transitional helper (`spike/supervised-helper/`) [VERIFIED prototype]

Qt launcher spawning the existing compat binary as a `QProcess` child,
polling name ownership on the system bus, restarting on crash.
Zero changes to compat code; ordering race solved by the daemon
spawning the child before starting displays.

Results (VM, real production binary on the real system bus):
- Startup: child started, `org.gnome.DisplayManager` owned,
  `Version="3.6.0"` answered. ✔
- Crash recovery: `kill -9` on the child → launcher logged the crash,
  name dropped, restarted the child (500 ms), name re-owned,
  `Version` answered again. ✔
- **Shutdown flaw demonstrated:** SIGTERM to the launcher killed the
  Qt app by the default signal action *without* running its
  `aboutToQuit` cleanup — the compat child was **orphaned and kept
  owning the name**, and a subsequent `systemctl start
  sddm-gnome-compat` failed (name taken). A production supervisor must
  handle SIGTERM/SIGINT explicitly, terminate/reap the child in all
  paths, and ideally set `PR_SET_PDEATHSIG` on the child (QProcess
  offers no pre-exec hook in the versions tested) so daemon SIGKILL
  cannot orphan it either. All fixable — but each is boundary tax
  that Options 1–2 do not have.
- Costs: a second binary and process to ship/version/supervise;
  name-ownership gap on every child restart; split journal/signalling.
  Verdict: acceptable only as a short transition, never permanent —
  the process boundary buys nothing once the channel code lives in
  the daemon (Options 1–2), because the PAM worker already provides
  the real isolation boundary *inside* either design.

## Comparison

| Criterion | 1 QtDBus-native | 2 Embedded GLib | 3 Supervised helper |
|---|---|---|---|
| peer pid+uid+starttime validation | ✔ via internal fd/SO_PEERCRED (undocumented API) | ✔ via GCredentials (production-identical) | ✔ (production code unchanged) |
| Reject timing | after handshake, in handler | auth-time, connection unusable | auth-time (in child) |
| Method-before-validation window | none reachable (nothing registered); dispatch race vs handler is the risk | none (registration synchronously in handler, as production) | none |
| Code reuse of proven compat logic | rewrite channel/verifier in QtDBus | reuse observer/framing/worker nearly verbatim | 100% (separate binary) |
| New daemon dependencies | libdbus headers (direct) | GLib/GIO direct link + thread | none (child binary) |
| Event-loop complexity | single Qt loop | Qt loop + GLib thread loop + bridging | single Qt loop + QProcess |
| API stability risk | **high** (`internalPointer`) | low (documented GLib APIs) | low |
| End-state cleanliness | native, one process | one process, two toolkits | two processes (transitional only) |

### Option 1 risk deep-dive: `internalPointer()`

`QDBusConnection::internalPointer()` is documented as an internal
implementation detail. Empirically on Fedora's Qt 6.12.1 / dbus-libs
1.16.6 it returns a usable `DBusConnection*` — the fd extracted from it
passed `SO_PEERCRED` with correct pid/uid. **That is evidence about
one Qt build, not an API contract.** Specific hazards:

- The returned pointer's *type* is not API: today it dereferences to a
  libdbus `DBusConnection`; a future Qt may return its private wrapper
  struct. Code would still compile (the return type is `void*`) and
  then misinterpret memory in a **root daemon** — crash or worse,
  silently wrong credentials.
- Even staying libdbus-backed, Qt may change when/how credentials are
  populated (we already observed `dbus_connection_get_unix_process_id`
  returning FALSE where GDBus populates credentials reliably).
- Mitigation if this route were chosen: startup self-probe (fd must be
  a valid unix socket, SO_PEERCRED must return sane pid/uid, detected
  peer must match a test client), version-gated build, and a tested
  fallback to Option 2. That probe/fallback machinery is permanent
  maintenance for an undocumented surface.

A successful prototype demonstrates *feasibility*, not long-term
stability. Treat accordingly.

## Criteria evaluation (all options)

1. **Peer PID/UID + starttime.** Opt1: ✔ via fd/SO_PEERCRED + `/proc`
   (libdbus peer getters unusable). Opt2: ✔ via `GCredentials` +
   `/proc`, production-identical. Opt3: ✔ production code unchanged.
2. **Reject before method invocation.** Opt2/3: ✔ auth-time (handshake
   fails; connection never usable). Opt1: ✔ outcome-equivalent (no
   object registered pre-validation, reject = disconnect) but
   validation is post-handshake in a queued handler — dispatch race
   must be engineered against.
3. **Socket ownership/perms/lifecycle.** All: socket file mode is
   toolkit-default at creation; production requires the existing
   chown+0600 fail-closed step before the address is handed out
   (feasible in all three; Opt2/3 keep the proven code path). Opt2
   additionally unlinks on shutdown — verified in the hardened
   prototype (below). Opt1: `QDBusServer` address known up-front, same
   hardening applied manually.
4. **Thread safety / Qt-main-thread integration.** Opt1: single loop,
   no bridging. Opt2: GLib thread + queued bridge **verified**;
   concurrent clients verified (below); requires include-order
   discipline (`signals` macro) and wakeup-based shutdown. Opt3:
   QProcess signals are main-loop native; child is a separate process.
5. **Clean shutdown/restart/cleanup.** Opt1: daemon quit closes
   connections; per-connection state is just the registered object.
   Opt2: verified sequence sigwait → quit → context wakeup → server
   stop → socket unlink → thread join (below). Opt3: **demonstrated
   orphan-on-SIGTERM flaw** in the naive launcher; systemd restart of
   the child works but the bus name flaps.
6. **Failure isolation / crash recovery.** Opt1/2: channel bugs crash
   the daemon (same blast radius as SDDM's existing Auth orchestration;
   daemon is `Restart=always` upstream). Opt3: child crash is
   contained and restarted (verified), but daemon crash orphans the
   child without PDEATHSIG engineering. In all options the *PAM
   worker* remains the isolation boundary that matters.
7. **Resource usage / operational complexity.** Opt1: leanest (one
   loop, small libdbus addition). Opt2: +1 thread, GLib already
   transitively present on Fedora GNOME systems but a new direct
   daemon link. Opt3: +1 process, +1 binary, +supervision logic.
8. **Maintainability across Qt/GLib upgrades.** Opt1: **worst** —
   undocumented pointer contract (above). Opt2: documented GLib APIs;
   main risk is the pragmatic Qt/GLib header friction, stable and
   well-known. Opt3: compat team tracks its own binary forever.
9. **Fit with upstream SDDM architecture.** Opt1: idiomatic QtDBus,
   matches existing adaptors; diverges on private-server validation.
   Opt2: foreign toolkit thread inside a Qt daemon — unusual upstream,
   but SDDM already forks a privileged helper for auth, so “daemon
   orchestrates, helper executes” remains the shape. Opt3: least
   upstream-like as an end state (a second DM-adjacent service).

### Option 2 hardening results (concurrency + shutdown) [VERIFIED, with failures recorded]

Test matrix (`embedded-glib/run-tests.sh`, 3 cycles; per cycle:
sequential legit client, concurrent 8 legit + 2 wrong-pid clients,
SIGTERM shutdown, socket/leftover/thread-join checks, 1 s Qt
heartbeat throughout). Environment: Fedora 45 VM, Qt 6.12.1,
GLib 2.90.2, dbus-libs 1.16.6.

**Two real defects were found and fixed by this hardening — both in
the spike harness/prototype, neither in the production daemon:**

1. **Test-harness fork bomb (caused two VM wedges).** The runner was
   named `concurrent.py`, shadowing Python's stdlib `concurrent`
   package: every `client.py` (script dir = `sys.path[0]`) importing
   `gi`→`asyncio` executed our `concurrent.py` as a module, spawning
   10 more clients recursively. Evidence: faulthandler traceback
   (`client.py` import → `asyncio` → `concurrent.py:36 communicate`),
   guest OOM-killer dumps in `serial.log` (30 invocations, swap
   exhausted, GNOME-session/sshd processes killed, guest clock
   frozen under memory thrash — *not* a kernel hang and not primarily
   an SSH problem; SSH banner timeouts were a symptom). Guest was
   recovered by QMP reset twice; a reset is **not** a pass and no
   result from those runs is claimed. Fix: renamed to
   `concurrent_clients.py` (+ warning comment). Lesson recorded in
   the file header.
2. **Shutdown hang in the prototype.** With a `QThread::started`
   slot doing the blocking GLib loop, `QThread::run()` enters its own
   `exec()` after the slot returns, so `thread.wait()` never returns
   (observed: “thread cleanup complete” printed, process still
   running 10 s after SIGTERM). Fix: plain `std::thread` for the
   GLib worker + sigwait watcher thread converting SIGTERM/SIGINT to
   a queued Qt quit → `g_main_context_wakeup()` → loop exit → server
   stop (which unlinks the socket; the explicit unlink then returns
   ENOENT, harmless) → `join()`.

**Final matrix result (after fixes, autologin session, greeter idle):
3/3 cycles PASS.** Per cycle: sequential echo rc=0; concurrent rc=0
(8/8 legit `REPLY echo:hello`, 2/2 wrong-pid rejected at handshake);
11 observer decisions/cycle (1 seq + 8 legit ACCEPT + 2 wrong
REJECT — per-pid registry correct under concurrency, no
cross-client interference); `clean-exit` shutdown with
`thread joined, exiting rc=0`; 0 leftover processes; 0 sockets left;
heartbeats present every cycle (Qt main thread responsive during
concurrent load *and* shutdown); server CPU 0.7–4.8% (no spin);
guest memory stable (~0.7–0.9 GB used incl. session), 0 python
processes after runs.

One intermediate cycle failed concurrent-client timing (one legit
client exceeded a 30 s harness timeout) while the VM sat at the
greeter screen burning ~60% CPU in Weston/greeter on 2 vCPUs; auth
decisions in that cycle were still all correct (8 ACCEPT/2 REJECT in
the server log). Re-run in a logged-in session passed cleanly.
Recorded here as an environment sensitivity of the *test*, with the
harness timeout raised to 90 s.

Private-channel lifecycle note: the prototype (like production
channels) owns no bus *name*, only a per-connection socket; “release
and reacquire” is demonstrated by each cycle's fresh server accepting
new clients immediately after the previous one's shutdown. Bus-name
release/reacquire evidence belongs to Option 3 above and to the
production daemon's host suite.

**Prototype verification ≠ production readiness.** The spike used a
filesystem expected-identity registry (production captures identity
via the system bus per channel), no PAM, no Manager object, 8-way
concurrency (production caps are separate), and one Qt/GLib build.
Stage 3 must re-verify under production conditions.

## Recommendation (for the G2 decision — not yet taken by the user)

**Adopt Option 2 (embedded GLib/GDBus thread in the SDDM daemon) for
Stage 3**, because it is the only option that simultaneously:
preserves the exact production peer-validation semantics (auth-time
reject, pid+uid+starttime, no weakened requirements), reuses the
proven channel/observer/framing/worker code nearly verbatim, and
puts GNOME compatibility *inside* the SDDM daemon process (no
permanent external service). Its costs are now known and bounded:
a GLib thread with disciplined bridging (all channel state owned by
the GLib thread; Qt side only via queued signals), include-order
hygiene for Qt/GLib macro collisions, and explicit wakeup-based
shutdown — all demonstrated working in the hardened prototype.

Option 1 remains a viable fallback *only* if the project accepts
permanent dependence on undocumented `internalPointer()` semantics
plus a registration-race fix and a libdbus build dependency — the
prototype proved feasibility on Qt 6.12.1, not long-term stability.
Option 3 is rejected as an end state: its process boundary buys no
isolation the PAM worker doesn't already provide, and the
demonstrated SIGTERM orphaning shows the supervision tax is real.

Remaining risks for Stage 3 (Option 2): threading discipline must be
enforced by design/review (no Qt-thread access to channel state);
GLib version drift in the daemon's link set; shutdown ordering vs
SDDM's own `SignalHandler` (SIGTERM must funnel through one path);
and the full production matrix (PAM flows, kill-9, rate limits) must
pass again with the channel code relocated — the host protocol suite
is the vehicle.

Security note: under no option were requirements weakened to fit the
toolkit — on the contrary, Option 1 required finding the SO_PEERCRED
path after libdbus's own peer-id getters proved unusable.
