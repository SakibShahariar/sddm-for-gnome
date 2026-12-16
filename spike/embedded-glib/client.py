#!/usr/bin/env python3
"""Spike client for embedded-glib server: announce pid/start/uid in
the per-pid registry, connect peer-to-peer, call Ping.
--wrong announces a bogus pid (file for a pid that is not the peer)."""
import os
import sys

import gi

gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib  # noqa: E402

REGISTRY = "/tmp/spike-glib/expected"


def starttime(pid):
    with open(f"/proc/{pid}/stat", encoding="utf-8") as fh:
        data = fh.read()
    fields = data[data.rindex(")") + 2:].split()
    return fields[19]


def main():
    wrong = "--wrong" in sys.argv
    pid = os.getpid()
    announce = pid + 999999 if wrong else pid
    os.makedirs(REGISTRY, exist_ok=True)
    with open(os.path.join(REGISTRY, str(announce)), "w", encoding="utf-8") as fh:
        fh.write(f"{starttime(pid)} {os.getuid()}\n")
    addr_file = os.environ.get("SPIKE_ADDR_FILE", "/tmp/spike-glib-address")
    with open(addr_file, encoding="utf-8") as fh:
        address = fh.read().strip()
    print(f"SPIKE-CLIENT pid={pid} wrong={wrong} address={address[:50]}...", flush=True)
    try:
        conn = Gio.DBusConnection.new_for_address_sync(
            address, Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT, None, None)
    except GLib.Error as e:
        print(f"SPIKE-CLIENT CONNECT-ERROR {e}", flush=True)
        return 4
    for attempt in range(10):
        try:
            reply = conn.call_sync(
                None, "/org/example/Spike", "org.example.Spike", "Ping",
                GLib.Variant("(s)", ("hello",)), GLib.VariantType("(s)"),
                Gio.DBusCallFlags.NONE, 2000, None)
            print(f"SPIKE-CLIENT REPLY {reply.unpack()[0]}", flush=True)
            return 0
        except GLib.Error as e:
            print(f"SPIKE-CLIENT attempt {attempt} ERROR {e}", flush=True)
            if "closed" in str(e).lower():
                return 4
    return 4


if __name__ == "__main__":
    sys.exit(main())
