#!/usr/bin/env python3
"""Non-privileged libgdm protocol probe / spec dumper.

Read-only: dumps the installed Gdm-1.0 typelib interface signatures and
probes org.gnome.DisplayManager.Manager.Version on the system bus
(the property GNOME Shell's canLock() checks). It never starts a
verification, never opens a reauthentication channel, and never calls
Lock/Unlock. Safe to run under any display manager.

Usage: ./protocol_probe.py [--probe-version]
"""
import argparse
import sys

import gi

gi.require_version("Gio", "2.0")
gi.require_version("Gdm", "1.0")
from gi.repository import Gdm, Gio, GLib  # noqa: E402


def _sig(a):
    return getattr(a, "signature", None) or getattr(a, "type_string", "?")


def dump_interface(iface_info, title):
    print(f"== {title}: {iface_info.name} ==")
    for m in iface_info.methods:
        ins = ", ".join(f"{a.name}({_sig(a)})" for a in m.in_args)
        outs = ", ".join(f"{a.name}({_sig(a)})" for a in m.out_args)
        print(f"  method {m.name}({ins}) -> ({outs})")
    for s in iface_info.signals:
        args = ", ".join(f"{a.name}({_sig(a)})" for a in s.args)
        print(f"  signal {s.name}({args})")
    for p in iface_info.properties:
        print(f"  property {p.name}({_sig(p)}) flags={p.flags}")
    if not (iface_info.methods or iface_info.signals or iface_info.properties):
        print("  (empty)")


def probe_version():
    print("== Probe: org.gnome.DisplayManager.Manager.Version ==")
    bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
    # Names currently owning a DisplayManager name on the system bus:
    reply = bus.call_sync(
        "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "ListNames", None, None,
        Gio.DBusCallFlags.NO_AUTO_START, -1, None)
    names = reply.unpack()[0]
    owners = [n for n in names if "DisplayManager" in n]
    print(f"  DisplayManager bus names present: {owners or '(none)'}")
    try:
        result = bus.call_sync(
            "org.gnome.DisplayManager",
            "/org/gnome/DisplayManager/Manager",
            "org.freedesktop.DBus.Properties", "Get",
            GLib.Variant("(ss)", ["org.gnome.DisplayManager.Manager", "Version"]),
            None, Gio.DBusCallFlags.NONE, -1, None)
        print(f"  Version = {result.unpack()[0].unpack()!r}")
        print("  -> canLock() gate would PASS (assuming systemd seats exist)")
    except GLib.Error as e:
        print(f"  Version probe failed: {e.domain}: {e.message}")
        print("  -> canLock() gate would FAIL (GNOME lock screen disabled)")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--probe-version", action="store_true",
                    help="also probe Manager.Version on the system bus")
    args = ap.parse_args()

    print(f"Gdm typelib: client type = {Gdm.Client.__name__}")
    for label, getter in [
        ("Manager", Gdm.Manager.interface_info),
        ("UserVerifier", Gdm.UserVerifier.interface_info),
        ("UserVerifierChoiceList", Gdm.UserVerifierChoiceList.interface_info),
        ("UserVerifierCustomJSON", Gdm.UserVerifierCustomJSON.interface_info),
    ]:
        dump_interface(getter(), label)

    if args.probe_version:
        probe_version()
    return 0


if __name__ == "__main__":
    sys.exit(main())
