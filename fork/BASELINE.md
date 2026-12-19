# Fork Baseline — Stage 1 Import Record

Approved direction: ARCHITECTURE.md (Stage 1 authorized). Decisions:
G1 Fedora 45 SRPM base · G3 distinct package identity
(`sddm-gnome-fork`, never replaces stock during development) ·
G4 no GDM code copied · G5 internal defaults only.

## Base identity

| Item | Value |
|---|---|
| Base SRPM | `sddm-0.21.0-16.fc45.src.rpm` |
| SRPM sha256 | `593d91e9cd9ed8ef1579482c57a6e110fd29eae4442c700396fc585e55ccdea2` |
| Obtained | `dnf download --source sddm` in the disposable Fedora 45 VM (never installed on the physical host) |
| Pristine tarball | `sources/sddm-0.21.0.tar.gz` (upstream `v0.21.0` archive) |
| Tarball sha256 | `f895de2683627e969e4849dbfbbb2b500787481ca5ba0de6d6dfdae5f1549abf` |
| Fedora spec (verbatim) | `fedora/sddm.spec.orig` sha256 `3511545e7b6338d1f883475acb75c99309f09d03301e71b64e371e1c55344646` |
| Fork spec | `sddm-gnome-fork.spec` (identity-only diff, below) |
| Package license (Fedora spec) | `GPL-2.0-or-later` |

## Fedora patch series (verbatim in `patches/fedora/`, never edited)

Applied by the spec's `%autosetup -p1` in this order; `extract.sh`
reproduces the same tree locally.

| Patch | Files | sha256 (first 12) | Touches |
|---|---|---|---|
| Patch0 `228778c2…patch` | 1 | `278ed4b121e7` | `CMakeLists.txt` (cmake 3.5 floor) |
| Patch1 `sddm-PR1876.patch` | 33 | `9b064fd0de38` | Qt6 theme/components port |
| Patch2 `sddm-0.21.0-fix-restart-greeter-…patch` | 5 | `01cb3b3e3c36` | `src/auth/Auth.cpp`, `src/helper/{HelperApp,UserSession}` (greeter restart after helper failure) |
| Patch3 `sddm-service-conflicts-…patch` | 1 | `85e623558514` | `services/sddm.service.in` (kmsconvt VT conflict) |
| Patch11 `0001-Delay-for-logind-…patch` | 3 | `9a0f1a271b5d` | `SeatManager`, `LogindDBusTypes` (logind race / seat0 fallback) |
| Patch101 `sddm-0.20.0-fedora_config.patch` | 1 | `8c00da2d7711` | `src/common/Configuration.h` (Fedora defaults) |
| Patch103 `sddm-0.18.0-environment_file.patch` | 1 | `8a8543104611` | `services/sddm.service.in` (+EnvironmentFile) |
| Patch104 `sddm-rpmostree-tmpfiles-hack.patch` | 1 | `7aab123bf0e5` | `services/sddm-tmpfiles.conf.in` |
| Patch105 `sddm-0.21.0-qt6greeter.patch` | 3 | `a9aebb07312f` | `Greeter.cpp`, greeter CMake (Qt6 greeter build) |

Extra SRPM sources verbatim in `sources/`: `sddm.pam`, `sddm-autologin.pam`,
`sddm-greeter.pam`, `sddm.conf`, `README.scripts`, `sddm.sysconfig`,
`sddm-x11.conf`, `sddm-systemd-sysusers.conf` (sha256 recorded in git;
verify with `sha256sum sources/*` against the SRPM extraction).

## Fork spec identity diff (complete list)

`diff fedora/sddm.spec.orig sddm-gnome-fork.spec` — nothing else differs:

1. `Name: sddm` → `sddm-gnome-fork`; `Release: 16` → `1` (fork release line).
2. `Summary` gains “(GNOME-compatible fork)”.
3. `Source0` tarball name hardcoded `sddm-%{version}` (contents dir keeps
   upstream name despite package rename).
4. Added `Conflicts: sddm`. (`Provides: service(graphical-login) = sddm`
   unchanged — service/binary identity stays `sddm`, and a hyphenated
   fork name is not a valid `service()` version token; caught by the
   first SRPM assembly attempt.)
5. Subpackages add `Conflicts: sddm-wayland-generic` / `sddm-x11` /
   `sddm-themes` so a fork install cleanly replaces stock subpackages.
6. `%autosetup -p1 -n sddm-%{version}` (tarball dir name).
7. Changelog fork entry.

Intentionally unchanged: binary names (`sddm`, `sddm-greeter`, helpers),
`display-manager.service` alias, user `sddm`, PAM service names, installed
paths, build flags (Qt6), and every source file. Installing the fork
therefore replaces stock SDDM in one transaction; rollback to stock
requires `--allowerasing` plus an explicit `systemctl enable
sddm.service` afterwards — see "Rollback / reinstall / TTY recovery"
below (issue #12; the one-liner previously stated here was wrong:
plain `dnf install -y sddm` refuses the transaction on `Conflicts:`).

## Rollback / reinstall / TTY recovery (issue #12; audit F5)

> **Warning — alias loss:** both packages ship the unit as
> `sddm.service` with `Alias=display-manager.service`, and the outgoing
> package's `%preun` removes `/etc/systemd/system/display-manager.service`
> during the swap. Immediately after a rollback or reinstall the unit is
> therefore **disabled/inactive** until explicitly enabled below; without
> that step the machine boots to a text TTY with no display manager.
> This is expected — run the `enable` step in the same sitting, ideally
> from a TTY or SSH shell.

Rollback to stock SDDM (exact VM-tested commands, Fedora 45):

```
sudo dnf install -y --allowerasing sddm sddm-themes
sudo systemctl enable sddm.service
sudo systemctl restart sddm.service   # or: sudo systemctl reboot
sync
```

- `--allowerasing` is mandatory: the fork declares `Conflicts: sddm`,
  and plain `dnf install -y sddm` refuses the transaction (verified).
- `sddm-themes` is not pulled in automatically by the main package on
  Fedora 45 (verified absent after a main-only swap).
- Verify before leaving the shell:
  `systemctl is-enabled sddm.service display-manager.service` →
  `enabled` / `alias`; `systemctl is-active sddm.service` → `active`.

Reinstall the fork (actual mock-built filenames;
`BUILD_MOCK=1 fork/build-srpm.sh` writes them to `fork/out/mock/`):

```
sudo dnf install -y --allowerasing \
  fork/out/mock/sddm-gnome-fork-0.21.0-1.fc45.x86_64.rpm \
  fork/out/mock/sddm-gnome-fork-themes-0.21.0-1.fc45.noarch.rpm \
  fork/out/mock/sddm-gnome-fork-wayland-generic-0.21.0-1.fc45.noarch.rpm
sudo systemctl enable sddm.service
sudo systemctl restart sddm.service   # or: sudo systemctl reboot
sync
```

- Dependencies: the main package requires the virtual
  `sddm-greeter-displayserver` — provided by **either**
  `sddm-gnome-fork-wayland-generic` (default; requires `weston`) **or**
  `sddm-gnome-fork-x11`; the two subpackages conflict with each other,
  install exactly one. `sddm-gnome-fork-themes` requires the main
  package at the same NEVRA. Remaining dependencies
  (`desktop-backgrounds-compat`, `kf6-kimageformats`, `system-logos`)
  are resolved by dnf from the repositories. The debuginfo/debugsource
  RPMs are not needed to install.
- Local mock RPMs are unsigned; dnf warns that OpenPGP checks were
  skipped for `@commandline` packages. Sign them, or accept for a
  personal install — do not fetch them from untrusted sources.

TTY recovery (no graphical session needed):

1. Ctrl+Alt+F3 (or a rescue/bootloader entry); log in with your normal
   account (sudo rights suffice).
2. `sync`, then run the stock rollback commands above verbatim.
3. Confirm `systemctl is-enabled sddm.service` → `enabled` before
   leaving the TTY.

`/etc/sddm.conf` and `/etc/sddm.conf.d/` are `%config(noreplace)` and
survive swaps; the fork-only `/etc/pam.d/sddm-gnome-unlock-password` is
removed with the fork and restored on reinstall.

## Phase 1 record (GNOME Wayland primary target, issue #14)

- Spec: dropped the `sddm-gnome-fork-x11` subpackage, its `Source16`
  (`sddm-x11.conf`, removed), the `x11` bcond, and the main package's
  `Requires: xorg-x11-xinit`. The X11 implementation code, enums, helper
  target and lifecycle branches are unchanged.
- Upgrade handling: main declares
  `Obsoletes: sddm-gnome-fork-x11 < %{version}-%{release}` and
  `Provides: sddm-gnome-fork-x11 = %{version}-%{release}`; Release
  bumped to 2 so existing installations actually upgrade. Verified
  relationships: the x11 subpackage owned only
  `/usr/lib/sddm/sddm.conf.d/x11.conf` and required
  `xorg-x11-server-Xorg`; the Wayland path depends on
  `sddm-greeter-displayserver`/`weston`, provided by
  `sddm-gnome-fork-wayland-generic` (no files), so removing x11 cannot
  remove Wayland-path files.
- Packaging test: `tests/packaging_test.sh`, run in CI (asserts no x11
  subpackage/source/dependency, Obsoletes/Provides present, Wayland
  requires/provides intact).
- Mock build: success. Final RPMs (0.21.0-2.fc45): main sha256
  `f6b17fedd44c7975c642ad5ea9ac62657feb035ffa3800f766d9eb88041ffcc4`,
  themes `b0fb1ea7…`, wayland-generic `3c2747c6…`.
- VM acceptance (Fedora 45): upgrade from an installed x11-subpackage
  set removed `sddm-gnome-fork-x11`, installed `wayland-generic`
  (now the `sddm-greeter-displayserver` provider) and removed
  `x11.conf`; GNOME session `Type=wayland`; XWayland verified by
  launching a GTK X11 client (`Xwayland :0` started); factory
  create/dedup same path with one greeter; weston+greeter crash →
  `exited with 2`, VT returned to the session; `rpm -V` shows only the
  expected runtime-directory metadata; manual rollback to 0.21.0-1 and
  restore to 0.21.0-2 both verified (`dnf history undo` cannot restore
  local-file RPMs); fresh package install verified.
- Known limits: X11 greeter/X11 session support remains in the source
  but is unshipped; GNOME X11 sessions are no longer a supported
  target (XWayland applications are unaffected and remain supported).

## Build & verification record (Stage 1)

- `fork/extract.sh` on the host: pristine tarball + all 9 Fedora patches
  apply cleanly (one hunk offset in Patch103). **[VERIFIED]**
- Isolated build: `fork/build-srpm.sh` assembles the SRPM from committed
  artifacts only (tarball sha256 verified in-script), then
  `BUILD_MOCK=1 fork/build-srpm.sh` built it in a `fedora-45-x86_64`
  mock chroot inside the disposable VM: **success in 15m53s**,
  producing `sddm-gnome-fork-0.21.0-1.fc45` (main 605K, themes 2.8M,
  wayland-generic 7.9K, x11 8.4K, debuginfo/debugsource, SRPM).
  **[VERIFIED 2026-12-16]**
- VM install (`dnf install --allowerasing` of main+themes+
  wayland-generic only — x11 and wayland-generic mutually conflict by
  design via the `sddm-greeter-displayserver` virtual provide, matching
  stock VM configuration): stock `sddm`/`sddm-themes`/
  `sddm-wayland-generic` erased in the same transaction; themes
  elarun/maldives/maya present. Note: stock `%preun` removes the
  `display-manager.service` alias, so `systemctl enable sddm.service`
  was run explicitly after install. **[VERIFIED]**
- Boot with fork: `sddm.service` active, autologin GNOME session starts,
  compat daemon active and owns `org.gnome.DisplayManager`
  (`Version="3.6.0"`). **[VERIFIED]**
- Greeter: with VM autologin temporarily disabled, logout
  (`loginctl terminate-session`) reaches the QML greeter (maldives
  theme renders, user prefilled, Session=GNOME selectable); greeter
  password login succeeds via PAM (`sddm-helper` journal) into a new
  Wayland seat0 session. **[VERIFIED — screenshots in VM shots/]**
- Compatibility daemon (byte-identical, unmodified) against the fork:
  lock engages (`LockedHint=yes`), correct password unlocks
  (`LockedHint=no`), no SELinux AVCs. **[VERIFIED]**

## Stage 3 record (embedded GLib/GDBus integration, G2 Option 2)

- Fork patch: `patches/fork/1000-gnome-compat-channels.patch`
  sha256 `c7e5dd6b730348f369e009b787710c5b64ad002c9c3fa60cca473c3376390821`
  (2,889 lines; applies cleanly to pristine+Fedora tree — dry-run
  verified). Spec: `Patch1000`, `Source18 sddm-gnome-unlock-password.pam`
  (sha256 `1c13b211…`, identical to standalone packaging file),
  `BuildRequires: pkgconfig(gio-unix-2.0)`, PAM file installed to
  `%{_sysconfdir}/pam.d/` (covered by the existing `sddm*` %files glob).
- Mock build with Patch1000 (`BUILD_MOCK=1 fork/build-srpm.sh`,
  fedora-45-x86_64 chroot): **success** — main RPM 623K (+themes/
  wayland/x11/debuginfo). Installed in VM (`rpm -Uvh --force
  --nosignature`, same-NEVRA replacement of the Stage-1 RPM):
  `/etc/pam.d/sddm-gnome-unlock-password` owned by the package,
  daemon owns `org.gnome.DisplayManager`, lock/unlock cycle passes,
  no AVCs. **[VERIFIED]**
- VM functional matrix against direct-built integrated daemon:
  lock/wrong/correct, expired-password flow, greeter login,
  Esc-cancel, 15 s timeout, locked-account rejection+recovery,
  daemon SIGKILL with live worker + restart recovery, SIGTERM
  clean stop (~125 ms), no AVCs. Details: RESEARCH.md §29.
- Standalone daemon: byte-identical, re-verified 73/73 on host.

## Provenance / licensing (G4)

Stage 1 imports Fedora packaging artifacts verbatim (SRPM contents) with
hashes above; no GDM source code is present or copied. Upstream SDDM is
mixed-license by directory (daemon/helper programs GPL headers, `src/auth`
library LGPL-2.1 headers — see ARCHITECTURE.md §8); the Fedora package
license is `GPL-2.0-or-later`. Our own future patches must carry a
provenance header (author/date/purpose/license) per UPSTREAM.md before
any code moves.

## Stage 4 record (PAM reauth via sddm-helper/Auth)

- Fork patch: `patches/fork/1001-helper-reauth.patch` sha256
  `31c834e7b8471f199b126d6de16a7d27ac01059e56c2685bdafcd98eaf957513`;
  applies cleanly on the Stage-3 tree (dry-run verified). Spec adds
  `Patch1001` (no new sources/packages; PAM service already from
  Stage 3).
- Mock build with Patch1000+1001: **success** (main RPM 630K).
  Installed in VM (`rpm -Uvh --force --nosignature`): helper cmdline
  `/usr/libexec/sddm-helper --reauth --pam-service
  sddm-gnome-unlock-password`, lock/unlock passes, no AVCs.
  **[VERIFIED]**
- VM matrix + integrated suite results: RESEARCH.md §30.2.
  Standalone daemon still byte-identical fallback (73/73 host).

## Stage 5 record (switch-user / transient displays)

- Patch1001 regenerated as the combined Stage 4+5 patch, sha256
  `0c9cc31b860caf0eafac1b6746e31fb22344b12832ba86010ebdb25adf447942`;
  Patch1000+1001 stack applies cleanly on pristine+Fedora tree
  (byte-identical result). Spec already carried Patch1001 from
  Stage 4 — no spec change needed for Stage 5.
- Mock build (Patch1000+1001): **success** (main RPM 632K);
  installed in VM, factory-created greeter + lock cycle pass,
  no AVCs. **[VERIFIED]**
- Two-user VM matrix: RESEARCH.md §31.2. Known upstream
  limitation recorded there (autologin-service sessions are not
  matched by SDDM's ReuseSession check after daemon restart).

## Cleanup #5 record (dead self_exe removal)

- Patch1002 (`1002-remove-dead-self-exe.patch`, sha256
  `a28d58adf87523d271a906606621eab72533ec1e68062b6cf9ccaccaa880db50`):
  removes the unused `self_exe` field/resolution/failure-path/free
  from `gnome-compat.c` only. Standalone `src/main.c` self_exe
  untouched (still used by its worker spawn).
- Stack pristine → Fedora → 1000 → 1001 → 1002 applies cleanly and
  reproduces the dev tree byte-identically (`diff -rq` clean).
- Mock build with Patch1002: **success**; RPM installed in VM,
  lock/unlock passes, no AVCs; `strings` on the RPM daemon shows
  no self_exe remnants. Integrated suite 74/74, standalone 73/73.

## Cleanup #11 record (VT STRINGIFY fix)

- Patch1004 (`1004-fix-vt-stringify.patch`, sha256
  `ff490b88d52b210112015651a1addbf913aea6956c04b85bf5d8c7f56ec18507`):
  one-line fix in `fetchAvailableVt()` — `QStringLiteral("tty%1").arg(SDDM_INITIAL_VT)`
  replaces the broken `STRINGIFY(SDDM_INITIAL_VT)` name. Patch1003
  (issue #6) is unmodified (sha256 `1b7c9c4f…`) and remains
  uncommitted with its spec line pending Commander sequencing;
  the spec Patch1004 line is likewise held in the working tree
  with #6's. Stack 1000→1001→1002→1003→1004 applies cleanly and
  reproduces the dev tree byte-identically (verified host-side).
- Mock build with the full working stack: **success**; RPM
  installed in VM, lock cycle passes, no AVCs.
- VM VT evidence: with the autologin session occupying tty1, the
  factory greeter now allocates tty2 (`seat0_2` path, greeter
  session on tty2, VT switch + render verified); with tty1 free
  the initial VT remains 1 (boot greeter/session layouts
  unchanged). Note: with `Relogin=true` the transient greeter
  additionally dies on its autologin attempt (upstream
  `attemptAutologin` on every display) — recorded as a separate
  upstream interaction for Commander/Stage-6 awareness, not
  introduced or worsened by this fix; validation used
  `Relogin=false` in the VM config only where noted.
- Suites: integrated 74/74, standalone 73/73.

## Cleanup #6 record (session-reuse service check backport)

- Patch1003 (`1003-reuse-autologin-service.patch`, sha256
  `1b7c9c4f4d3fd252a201000eac4f3dfa87d060578d3910f3210bf9d6a9789cc7`):
  `Display::startAuth` reuse search now accepts logind sessions with
  service `sddm` **or** `sddm-autologin` (state must still be
  `online`; password verification still precedes reuse activation).
  Mirrors current upstream; inherited gap in the pinned 0.21.0 base,
  not fork-introduced. Committed together with the spec Patch1003
  line after #11 landed separately (Patch1004 untouched).
- VM acceptance (mock-RPM daemon = Patch1000+1001+1002+1003+1004):
  (1) autologin session on tty1 → lock → factory greeter on tty3 →
  greeter login reuses the **same logind session id**, unlocked;
  (2) daemon SIGKILL restart variant: pre-restart autologin session
  persists (online/locked), fresh daemon's greeter login reuses
  the **same pre-restart session id**; (3) `sddm`-service session
  reuse regression passes (same id reactivated).
  Graceful `systemctl restart` ends autologin sessions (daemon stop
  terminates its session helper — pre-existing SDDM behavior, also
  present upstream); SIGKILL restart preserves them.
- Suites: integrated 74/74, standalone 73/73. Mock build with the
  full stack: success (see #11 record; same tree). VM autologin
  config restored to `Relogin=true` after testing (the only VM
  config deviation during #6/#11 validation was
  `Relogin=false`, used to isolate the #11 VT-allocation fix from
  the upstream autologin-on-transient-display interaction filed
  under #9's scope notes).

## F1 record (transient greeters never attempt autologin, issue #13)

- Patch1005 (`1005-transient-greeter-no-autologin.patch`, sha256
  `d058a5ab5ccd18cf3df1a1da09e3bb6af5b43ea06507f092aa86655bc424187b`):
  explicit `m_isTransientGreeter` flag on `Display`, set by the two
  transient-greeter creation paths (`SeatManager::ensureGreeterDisplay`
  factory path and `SeatManager::switchToGreeter`) via a defaulted
  `Seat::createDisplay(..., transientGreeter=false)` parameter.
  `Display::displayServerStarted()` skips the autologin branch for
  flagged displays, so factory greeters always show the login screen
  even with `Relogin=true`. Boot/first and post-logout
  (`Seat::displayStopped` when no displays remain) displays stay
  unflagged — autologin and Relogin semantics unchanged. No VT,
  crash-recovery, or factory-completion (#7/#9) changes.
- Stack pristine → Fedora → 1000–1005 applies cleanly and reproduces
  the dev tree byte-identically (verified in /tmp, `diff -rq` clean).
- Mock build with Patch1005: **success** (10m33s build phase; main
  RPM 632K, daemon sha256 `f48b69f7…` vs `7099e255…` pre-F1).
  Installed in VM via `rpm -Uvh --force --nosignature`.
- VM acceptance (Fedora 45, mock-RPM daemon, `Relogin=true` unless
  noted): (1) reboot → boot autologin session 1; (2) lock → factory
  greeter on tty2 renders as a usable login screen, journal shows
  only the `sddm-greeter` session opening — **no** second
  `sddm-autologin` session attempt (pre-fix this crashed a second
  gnome-session and stranded a black screen); (3) user2 login at the
  transient greeter (new session, own VT); (4) switch back → original
  session id reused + unlocked; (5) logout of the autologin session →
  normal display autologins again (new session id, same second in
  journal); (6) `Relogin=false`: password login at greeter, switch,
  and reuse all work (config restored to `Relogin=true` after);
  (7) reuse intact for both services — `sddm-autologin` sessions
  (ids 1, 8) and `sddm` sessions (id 11) reactivated by greeter login
  with the same logind id. No SELinux AVCs.
- Suites: standalone 73/73 on host; integrated suite runs in CI on
  this commit (host has no cmake; nothing installed on the physical
  host for this). Issue #7 (stranded VT) and #9 (factory
  success-when-usable) explicitly out of scope and still open.

## Issue #7 record (Wayland greeter crash propagation)

- Patch1006 (`1006-waylandhelper-crash-propagation.patch`, sha256
  `a4562eb9e289b079397cb19f84902de6e7899f3b23452b66981f6c350b7bc4b0`):
  `WaylandHelper` gains explicit intentional-stop tracking
  (`m_stopping`, set first in `stop()` before any `waitForFinished`
  nested event-loop processing). Unexpected compositor exit (any
  status while not stopping) and unexpected greeter exit (nonzero or
  crash while not stopping) now exit `HELPER_SESSION_ERROR` instead
  of `quit()`/0, so `HelperApp` reports session failure,
  `Greeter::onHelperFinished` emits `failed()`, and
  `Display::stop()` → `Seat::displayStopped()` runs VT recovery.
  Clean greeter exit (normal post-login path) keeps `quit()`/0
  success; intentional teardown (guarded by `m_stopping`) never
  misclassifies. Investigation showed this signaling swallow — not
  `terminalId()` selection — was the operative defect: all crash
  paths except starter-kill previously exited 0/`OTHER` and were
  ignored, leaving a stale display in `Seat::m_displays` (also the
  audit F3 logout-poisoning mechanism). `terminalId()`,
  session-VT bookkeeping, `displayStopped()`, `jumpToVt`, X11, and
  #9 factory readiness deliberately untouched.
- Exit-code race (verified, Qt 6.12.1 in the VM, micro-test with real
  QProcess children): `QCoreApplication::quit()` is `exit(0)`, so a
  clean greeter exit delivered *after* the compositor handler's
  `exit(HELPER_SESSION_ERROR)` overwrites the failure code with 0
  (same-stack order reproduced: `exit(2); quit()` → return 0; with two
  simultaneously exiting children, 4/20 runs delivered both handlers
  and returned 0 despite the compositor failing first). Fixed with a
  sticky `m_failed` flag: a failure sets it, and the clean-greeter
  branch only calls `quit()` when it is unset (fixed-handler re-runs
  return 2 whenever the failure is delivered). Order-2 (clean greeter
  delivered first, compositor failure after) still ends in
  HELPER_SESSION_ERROR when both are delivered; if only the greeter
  event is delivered before loop exit the helper exits 0, which is the
  normal post-login success path (compositor then torn down
  intentionally with `m_stopping` set).
- Reverse order verified with independent QProcess children (same
  registration order as WaylandHelper, 40+ runs each): the greeter
  clean-exit handler can be delivered *first* while the compositor is
  already dead but its finished signal is undelivered and
  `QProcess::state()` still reports `Running` (un-reaped zombie) —
  pre-fix control returned 0 in 2/40 such runs. Fixed by checking
  `/proc/<pid>/stat` state `Z` (helper `processAlreadyDead`) in the
  clean-greeter branch before `quit()`: fixed runs return 2 in every
  compositor-dead case (9/9 across modes) and 0 only when the
  compositor is verifiably alive at decision time (7/60; mode I).
- Parser hardening (Commander review): `processStatIndicatesDead()`
  (inline, `waylandhelper.h`) treats state `Z` **and** `X` as dead,
  treats empty/malformed data as dead (unknown is never taken as
  alive), and locates the state after the LAST `)` so a comm
  containing spaces/parentheses parses correctly; missing/unreadable
  `/proc` entries are dead in `processAlreadyDead()`. Focused unit
  tests (`tests/integrated/procstat_test.cpp`, run in CI):
  15/15 checks (Z, X, R/S/D/T/I, comm with spaces/parens, empty,
  no-parenthesis, no-state, spaces-only, garbage).
- Strict state validation (Commander review): only the documented
  Linux states `R S D T t Z X I` are accepted; any other character
  (e.g. `?`, `Q`) is malformed → dead, and the state must be followed
  by whitespace or end of data (so `Sx` is rejected, not read as
  `S`). Focused tests extended to 22 checks (adds t, end-of-data,
  tab delimiter, ?, Q, Sx, Zx).
- Truncated-record rejection (Commander review): the state must be
  followed by whitespace (space/tab); end-of-data right after the
  state is malformed → dead, including a dead-state character like
  `1234 (weston) Z`. Focused tests now 23 checks.
- Stack pristine → Fedora → 1000–1006 applies cleanly and reproduces
  the dev tree byte-identically (verified in /tmp, `diff -rq` clean).
- Mock build with Patch1006: **success** (main RPM 632K;
  `sddm-helper-start-wayland` sha256 `106e3d40…`). Installed in VM
  via `rpm -Uvh --force --nosignature`.
- VM acceptance (mock-RPM daemon; every kill with PIDs, VT
  before/after, logind state, and journal `exited with 2` recorded):
  simultaneous weston+greeter kill → auto-return to surviving VT
  with boot-autologin, fresh-login sole, reuse-sole, user2, and
  multi-display (last-display) survivors; weston-only and
  greeter-only kills → same recovery; starter-kill unchanged;
  sessions alive+locked after every crash, unlock succeeds after;
  clean greeter exit at password login does **not** terminate the
  new session (helper alive minutes later, no `exited with 2`);
  logout of last session after crash recoveries creates a fresh
  greeter (F3 fixed); `Relogin=true` logout→autologin and Patch1005
  transient-greeter behavior intact; Patch1004 VT allocation
  intact (greeter gets lowest free VT throughout). One unlock
  attempt received a garbled password from the QMP harness and was
  correctly rejected by PAM; retry unlocked. No SELinux AVCs,
  Enforcing throughout.
- Suites: standalone 73/73 on host (one transient timing flake on
  first run, green on re-run; standalone code untouched); integrated
  suite in CI on this commit. Helper-only-kill orphan behavior
  (audit R2) explicitly out of scope, unchanged.

## Issue #9 record (factory success only when the greeter is usable)

- Patch1007 (`1007-factory-display-readiness.patch`, sha256
  `245da49171f29e2448e37dbe3ed7f830a2e0a639ebda220e51eac8af68967823`):
  - **Readiness:** `Display` treats a delivered `SocketServer::connected`
    (greeter `GreeterProxy` sent `Connect`) as usable, exposed via
    `isGreeterConnected()`/`greeterConnected()`. Proves the greeter
    process and its QPA display connection are up; does not prove QML
    rendering or PAM health.
  - **Association:** `Seat` owns the active factory token and a
    `QPointer<Display>` requested display; only that display can
    complete the request. The path/VT is computed at ready time
    (`terminalId()`), never cached, so an X11-user fallback or
    replacement reports its own path.
  - **Failure:** greeter `HELPER_SESSION_ERROR` (unless `displayStopped`
    creates the existing empty-seat replacement, which inherits
    `transientGreeter`), new `Greeter::startFailed` for
    `HELPER_AUTH_ERROR` (scoped to the factory display; boot greeters
    unaffected), `Seat::displayRetryExhausted`, fallback exhaustion, and
    the 20 s GLib backstop (`COMPAT_DISPLAY_TIMEOUT_SEC`) all complete
    the token as failure. A failed never-usable display is removed and
    the VT recovered.
  - **Cancellation/ownership:** one terminal transition in GLib
    (`done`) with per-waiter reply guards; caller watches subscribe to
    `NameOwnerChanged` then verify `GetNameOwner` (race-free by D-Bus
    ordering); the last vanished waiter invalidates the token. Qt cancel
    is first-handler-wins: it clears the token before checking
    connectedness, adopts a connected greeter, removes an unconnected
    one. Late Qt results are ignored. Pending invocations receive a
    shutdown error at daemon stop (O6).
- Stack pristine → Fedora → 1000–1007 applies cleanly and reproduces
  the dev tree byte-identically (verified in /tmp, `diff -rq` clean;
  Patch1000–1006 hashes unchanged).
- Mock build with Patch1007: **success**; installed in VM
  (`/usr/bin/sddm` sha256 `6e60728a…`), boot autologin verified.
- Suites: integrated **84/84** (adds factory failure, timeout+late
  completion (no stub), concurrent dedup one-creation, vanished-caller
  cancellation); standalone 73/73.
- VM acceptance: normal factory create + dedup → same
  `seat0_2` path, one greeter; broken compositor exec → immediate
  factory error, no orphan processes; compositor without socket →
  error at 15 s (under the 20 s backstop), no orphan; greeter
  AUTH_ERROR → error in ~1 s; X11 retry exhaustion → error and VT
  recovered to the session (pre-fix this stranded tty2); Patch1006
  crash spot-check → `exited with 2`, VT returned, session survived
  and unlocked; SELinux Enforcing, no AVCs.
- Known limits: X11-rootful is excluded from the bounded guarantee
  (unbounded `readLine` in `XorgDisplayServer::start`); X11-user
  fallback success and Relogin-owned replacement were not separately
  VM-verified in this round; multi-seat remains single-seat in the VM.

## Issue #9 follow-up record (async waiter ownership)

- Patch1008 (`1008-waiter-async-ownership.patch`, sha256
  `e92482e9119cee531a671b5b2cd296d0b4e69063cfdf4ecc6a9423ac6985b2c0`):
  `caller_name_alive()`'s synchronous `GetNameOwner`
  (`g_dbus_connection_call_sync`, 5 s, GLib thread) is replaced by an
  asynchronous `g_dbus_connection_call` with its own callback; the
  `NameOwnerChanged` subscription is installed before the check, so a
  vanish in between is never missed and either callback may cancel the
  waiter (idempotent via `removed`).
- Waiter ownership: `PendingInvocation` is refcounted (list ref +
  in-flight owner-check ref). Each waiter owns its `NameOwnerChanged`
  subscription; detaching unsubscribes it, and the waiter is released
  when the list and any in-flight callback have dropped their refs.
  The global `vanish_watches` list is gone; multiple waiters from one
  caller have independent watches. The last cancelled waiter completes
  the pending display once (single `done` transition, one Qt cancel).
- Focused integrated checks: caller alive at registration (normal
  factory success), vanished caller cancels exactly once, and one of
  two vanished callers keeps creation alive for the other
  (`tests/test_protocol.py`). The suite is 86/86; the standalone suite
  is 73/73.
- VM re-checks on the Patch1007 RPM (Patch1008 changes waiter plumbing
  only): X11-user display start does not reach greeter readiness in this
  VM; the factory now returns an error at the 20 s backstop with the
  session VT intact (previously a false success). Relogin-owned
  replacement remains not separately reproducible in the VM (the
  replacement path requires an empty seat, which cannot occur while the
  calling session exists); documented as a limitation, covered by the
  code path and integrated cancellation tests.
- Pre-existing synchronous calls in the factory entry
  (`GetConnectionCredentials`/logind session resolution, Manager paths)
  are unchanged and out of this follow-up's scope.

## Deployment Phase D record (Cage greeter compositor, cursor baseline)

On the Fedora 45 Latitude 7480 (Intel HD 620, i915), after the fork was
deployed:

- **Weston DRM greeter: cursor invisible** (pointer events delivered;
  hover worked under the pointing stick). Stock upstream SDDM behaved the
  same, so this is not fork-specific. Nested Weston displayed both
  compositor and client cursors; the Pixman renderer did not restore
  visibility; the i915 cursor plane stayed hidden in captures; the debugfs
  framebuffer interface exposes metadata only. Root cause not proven.
- **Cage 0.3.1 (`cage -s`, wlroots 0.20.2) accepted as greeter
  compositor:** the cursor is visible. `CompositorCommand=cage -s`.
- **UI scaling:** `GreeterEnvironment=QT_SCALE_FACTOR=1.6666667` (GNOME
  monitor scale 1.6667 on 2560x1440) made the greeter legible; accepted.
- **Xcursor selection** (nominal sizes measured from the files; algorithm
  from upstream `_XcursorFindBestSize`: nearest size, ties keep the first
  TOC entry):
  - Bibata-Material-Peach: 16, 20, 22, 24, 28, 32, 48, 64, 72, 84, 96.
  - Adwaita: 24, 30, 36, 48, 72, 96.
  - Request 24 -> 24 px; request 40 -> 32 px (32/48 tie, 32 first);
    request 48 -> exact 48 px.
- **`CursorSize=40` still looked small** (consistent with the 32 px
  selection). **`CursorSize=48` passed visually and is the accepted
  working baseline.**

Final configuration hashes:

- `10-sddm-setup.conf` sha256
  `cf363b4c53363d340a904354e86e322fae6bbea51530c64e374b2244bfd6c297`
  (`CompositorCommand=cage -s`, `QT_SCALE_FACTOR=1.6666667`).
- `30-cursor.conf` sha256
  `911cb087eb320557809deb8796348c59297d3ad8ccc8fc1ab064eee6bfa49438`
  (`Bibata-Material-Peach`, 48).
- 24 px rollback preserved at
  `/root/dm-backup/30-cursor.conf.before-size48-test-20261219-205852`
  (sha256 `e47ca00c50640f75a0335cea88ad543dbd7a910b4517cc770912292aa104b127`).

Password login from the Cage greeter succeeded and the GNOME Wayland
session was recovered.

Measured vs source-based: the nominal sizes and TOC order (file parsing),
screenshot cursor absence, and the visual 24/40/48 results are measured;
the selection algorithm, Cage's `XCURSOR_*` reading and Weston's own
cursor behaviour are source-based explanations; hardware-plane causation
is not proven. Touchpad movement, pointing-stick movement and hover
response were not individually verified in the 48 px round (stick hover
was observed in an earlier greeter round).
