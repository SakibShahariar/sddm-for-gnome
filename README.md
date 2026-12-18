# sddm-for-gnome

> **Status: password-only MVP implemented and VM-validated**
> (GNOME lock/unlock under SDDM via PAM verified in a disposable
> Fedora 45 VM; see `RESEARCH.md` Phase 3 results, §26). Not yet
> deployed to any daily machine.

Make GNOME's native screen locking work when SDDM is the display manager,
without giving up SDDM's customizable QML greeter.

## Problem

With SDDM as the display manager, GNOME starts fine — but `Super+L` does
nothing and GNOME shows *"Screen Lock disabled — Screen Locking requires
the GNOME display manager"*. GNOME Shell only creates its lock screen when
a daemon owning `org.gnome.DisplayManager` answers a version probe, and
unlocking brokers PAM through GDM's reauthentication channel. Stock SDDM
provides neither.

## Approach (proposed)

A small separate compatibility daemon implementing the
`org.gnome.DisplayManager` surface GNOME actually needs — `Manager`
(`Version`, `Register*`, `OpenReauthenticationChannel`), a `UserVerifier`
PAM broker on a private per-unlock D-Bus channel, and
`LocalDisplayFactory.CreateTransientDisplay` for user switching — leaving
SDDM and GNOME Shell unmodified. See `RESEARCH.md` for the full
source-traced analysis, SDDM-vs-GDM comparison, Fedora packaging notes,
security considerations, testing strategy, and phased plan.

## Supported target

The supported target is **GNOME on Wayland** (Fedora). GNOME X11 sessions
are no longer a supported target for this project. XWayland applications
still work inside the GNOME Wayland session: XWayland is started by Mutter
as part of the session, and SDDM does not manage it.

The X11 greeter subpackage (`sddm-gnome-fork-x11`) is no longer shipped;
the Wayland greeter configuration (`sddm-gnome-fork-wayland-generic` with
Weston) is the only greeter package. Existing installations are upgraded
through the main package's `Obsoletes`/`Provides` for the old subpackage.

## Installing / rolling back the fork

Build RPMs in a Fedora 45 VM/container (`BUILD_MOCK=1 fork/build-srpm.sh`;
output in `fork/out/mock/`), then install the main, themes, and
wayland-generic packages with `dnf install --allowerasing` and enable
the unit with `systemctl enable sddm.service`. Replacing the display
manager removes the `display-manager.service` alias until the unit is
re-enabled, so rehearse the rollback from a TTY (Ctrl+Alt+F3) before
relying on a graphical boot. Stock rollback:

```
sudo dnf install -y --allowerasing sddm sddm-themes
sudo systemctl enable sddm.service
sudo systemctl restart sddm.service   # or: sudo systemctl reboot
systemctl is-active sddm.service      # expect: active
```

Exact fork-reinstall filenames/dependencies and the full TTY recovery
procedure are in `fork/BASELINE.md`, "Rollback / reinstall / TTY
recovery" (issue #12).

## Documents

- [`RESEARCH.md`](RESEARCH.md) — upstream architecture audit (2026-12-16)
  covering SDDM, GDM, GNOME Shell, gnome-session, gnome-settings-daemon,
  and systemd-logind, with file-level source references. Includes the
  Phase 2 validation (§§11–18) and Phase 2.1 blocker resolution
  (§§19–25).
- [`tests/protocol_probe.py`](tests/protocol_probe.py) — non-privileged
  libgdm protocol probe/spec dumper (no daemon; see
  `RESEARCH.md` §23.3).

## License

GPL-2.0 (see [`LICENSE`](LICENSE)), matching SDDM/GNOME component licensing.
