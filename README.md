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
