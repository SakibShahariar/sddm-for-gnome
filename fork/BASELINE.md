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
paths, build flags (Qt6), and every source file. Installing the fork in
the VM therefore replaces stock SDDM in one transaction; rollback is
`dnf install -y sddm` (the fork's `Conflicts:` makes dnf remove the fork).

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

## Provenance / licensing (G4)

Stage 1 imports Fedora packaging artifacts verbatim (SRPM contents) with
hashes above; no GDM source code is present or copied. Upstream SDDM is
mixed-license by directory (daemon/helper programs GPL headers, `src/auth`
library LGPL-2.1 headers — see ARCHITECTURE.md §8); the Fedora package
license is `GPL-2.0-or-later`. Our own future patches must carry a
provenance header (author/date/purpose/license) per UPSTREAM.md before
any code moves.
