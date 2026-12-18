# Upstream Tracking Strategy

**Primary upstream: the Fedora `sddm` package (SRPM).** The fork's goal is
Fedora integration with packaging compatibility (decision G1), so we rebase
onto new Fedora SRPMs (release `-16` → `-17`…, new Fedora versions)
rather than chasing upstream git directly.

**Secondary upstream: `github.com/sddm/sddm`.** The pristine tarball is an
upstream release archive. Several Fedora patches are submitted upstream
(PR1876, PR2103, PR2166, PR1494 per spec comments); when a new Fedora
SRPM drops a patch (merged upstream or obsoleted), we drop it identically
and record why in BASELINE.md. We never silently carry a Fedora patch
Fedora itself removed.

## Patch discipline

- `patches/fedora/` — verbatim Fedora SRPM patches. **Never edited.**
  Changes = new SRPM import (below).
- `patches/fork/NNNN-<slug>.patch` — *our* changes, numbered from 1000,
  applied after the Fedora series via spec `Patch1000+:` entries.
  Each patch carries a provenance header: author, date, purpose,
  license (G4 — no GDM-derived code; implement from protocol spec /
  independently verified behavior and say so).
- Generated trees (`work/`, `out/`) are gitignored; only tarball +
  patches + spec + docs are committed. The spec identity diff lives in
  `sddm-gnome-fork.spec` itself (keep it minimal — see BASELINE.md).

## Rebase procedure (new Fedora SRPM)

1. In the VM: `dnf download --source sddm` at the target release;
   record NEVRA + sha256. Extract SRPM alongside current artifacts.
2. Diff the new Fedora spec against `fedora/sddm.spec.orig` and against
   `sddm-gnome-fork.spec`: re-apply only the enumerated identity changes;
   if Fedora changed build/install logic, adopt it and re-verify the
   identity diff is still complete.
3. Diff patch sets: added/removed/renamed patches; verify each new
   patch applies (run `extract.sh` updated with the new list/order).
   Confirm tarball sha256 pin update in `build-srpm.sh`.
4. `BUILD_MOCK=1 fork/build-srpm.sh` in the VM; full VM matrix
   (boot → greeter → login → logout → compat lock/unlock → rollback).
5. Update BASELINE.md tables/hashes/build record; bump fork `Release:`
   independent of Fedora's (fork release line tracks *our* builds on a
   given base).

## Security updates

Track Fedora SRPM security rebuilds promptly via the same procedure.
Emergency path: build the unmodified Fedora SRPM (identity diff dropped)
and install that — the fork must never delay a security fix.

## Rollback

Rollback to stock and reinstall of the fork are documented with exact
VM-verified commands in BASELINE.md ("Rollback / reinstall / TTY
recovery", issue #12). In short: because the fork declares
`Conflicts: sddm`, the swap needs
`dnf install -y --allowerasing sddm sddm-themes` followed by
`systemctl enable sddm.service` — the outgoing `%preun` removes the
`display-manager.service` alias, so without the enable step no display
manager is enabled. The compatibility daemon is fork-agnostic and
works with either package; `/etc/sddm.conf*`
is package-managed config — back it up before first fork install on any
machine (done in the VM for Stage 1).
