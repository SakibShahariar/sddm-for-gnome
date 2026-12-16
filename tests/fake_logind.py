#!/usr/bin/env python3
"""Fake logind + fake SDDM Seat for protocol tests.

Runs on the bus addressed by DBUS_SYSTEM_BUS_ADDRESS (the test harness
points the daemon and this script at a private dbus-daemon). Implements
just enough of org.freedesktop.login1 (Manager.GetSessionByPID,
ListSessionsEx, UnlockSession; Session/User properties) and
org.freedesktop.DisplayManager.Seat.SwitchToGreeter for the daemon's
validation paths. Records UnlockSession / SwitchToGreeter calls to
$FAKE_LOGIND_LOG (one line each, flushed).
"""
import os
import sys

import gi

gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib  # noqa: E402

UID = int(os.environ.get("FAKE_UID", str(os.getuid())))
USERNAME = os.environ.get("FAKE_USERNAME", "testuser")
SESSION_ID = os.environ.get("FAKE_SESSION_ID", "2")
# Real logind escapes object-path components (session id "2" -> "_32",
# uid 1000 -> "_1000"); mirror that so daemon parsing is exercised
# against realistic shapes.
SESSION_PATH = f"/org/freedesktop/login1/session/_{ord(SESSION_ID[0]):02X}{SESSION_ID[1:]}"
USER_PATH = f"/org/freedesktop/login1/user/_{UID}"
SEAT_PATH = "/org/freedesktop/login1/seat/seat0"
LOG = os.environ.get("FAKE_LOGIND_LOG", "/dev/null")

MANAGER_XML = """
<node>
  <interface name="org.freedesktop.login1.Manager">
    <method name="GetSessionByPID">
      <arg name="pid" type="u" direction="in"/>
      <arg name="session" type="o" direction="out"/>
    </method>
    <method name="ListSessionsEx">
      <arg name="sessions" type="a(sususssbto)" direction="out"/>
    </method>
    <method name="UnlockSession">
      <arg name="session_id" type="s" direction="in"/>
    </method>
  </interface>
</node>
"""

SESSION_XML = """
<node>
  <interface name="org.freedesktop.login1.Session">
    <property name="Id" type="s" access="read"/>
    <property name="User" type="(uo)" access="read"/>
    <property name="Class" type="s" access="read"/>
    <property name="Type" type="s" access="read"/>
    <property name="Seat" type="(so)" access="read"/>
    <property name="State" type="s" access="read"/>
    <property name="TTY" type="s" access="read"/>
    <property name="LockedHint" type="b" access="read"/>
  </interface>
</node>
"""

USER_XML = """
<node>
  <interface name="org.freedesktop.login1.User">
    <property name="Uid" type="u" access="read"/>
    <property name="Name" type="s" access="read"/>
  </interface>
</node>
"""

SEAT_XML = """
<node>
  <interface name="org.freedesktop.DisplayManager.Seat">
    <method name="SwitchToGreeter"/>
    <property name="CanSwitch" type="b" access="read"/>
  </interface>
</node>
"""


def log_line(text):
    with open(LOG, "a", encoding="utf-8") as fh:
        fh.write(text + "\n")
        fh.flush()
    print(text, flush=True)


def manager_method(conn, sender, path, iface, method, params, inv, data=None):
    if method == "GetSessionByPID":
        (pid,) = params.unpack()
        print(f"fake-logind: GetSessionByPID({pid}) -> {SESSION_PATH}", flush=True)
        inv.return_value(GLib.Variant("(o)", (SESSION_PATH,)))
    elif method == "ListSessionsEx":
        entry = (SESSION_ID, UID, USERNAME, "seat0", 1, "user", "tty2",
                 False, 0, SESSION_PATH)
        inv.return_value(GLib.Variant("(a(sussussbto))", ([entry],)))
    elif method == "UnlockSession":
        (sid,) = params.unpack()
        log_line(f"UNLOCK {sid}")
        inv.return_value(None)
    else:
        inv.return_error_literal(
            Gio.DBusError, Gio.DBusError.UNKNOWN_METHOD,
            f"unknown method {method}")


def session_get_prop(conn, sender, path, iface, prop, data=None):
    values = {
        "Id": GLib.Variant("s", SESSION_ID),
        "User": GLib.Variant("(uo)", (UID, USER_PATH)),
        "Class": GLib.Variant("s", "user"),
        "Type": GLib.Variant("s", "wayland"),
        "Seat": GLib.Variant("(so)", ("seat0", SEAT_PATH)),
        "State": GLib.Variant("s", "online"),
        "TTY": GLib.Variant("s", "tty2"),
        "LockedHint": GLib.Variant("b", False),
    }
    return values[prop]


def user_get_prop(conn, sender, path, iface, prop, data=None):
    values = {
        "Uid": GLib.Variant("u", UID),
        "Name": GLib.Variant("s", USERNAME),
    }
    return values[prop]


def seat_method(conn, sender, path, iface, method, params, inv, data=None):
    if method == "SwitchToGreeter":
        log_line("SWITCH_GREETER seat0")
        inv.return_value(None)
    else:
        inv.return_error_literal(
            Gio.DBusError, Gio.DBusError.UNKNOWN_METHOD,
            f"unknown method {method}")


def seat_get_prop(conn, sender, path, iface, prop, data=None):
    return GLib.Variant("b", True)


def register(conn, path, xml, method_cb, prop_cb):
    node = Gio.DBusNodeInfo.new_for_xml(xml)
    iface = node.interfaces[0]
    return conn.register_object(path, iface, method_cb, prop_cb, None)


def on_name_acquired(conn, name):
    print(f"fake-logind: acquired {name}", flush=True)


def on_name_lost(conn, name):
    print(f"fake-logind: lost {name}", file=sys.stderr, flush=True)


def main():
    conn = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
    register(conn, "/org/freedesktop/login1", MANAGER_XML,
             manager_method, None)
    # seat0 path used by SDDM: /org/freedesktop/DisplayManager/Seat0
    # (daemon constructs it from seat name "seat0").
    register(conn, SESSION_PATH, SESSION_XML, None, session_get_prop)
    register(conn, USER_PATH, USER_XML, None, user_get_prop)
    register(conn, "/org/freedesktop/DisplayManager/Seat0", SEAT_XML,
             seat_method, seat_get_prop)
    Gio.bus_own_name_on_connection(
        conn, "org.freedesktop.login1", Gio.BusNameOwnerFlags.NONE,
        on_name_acquired, on_name_lost)
    Gio.bus_own_name_on_connection(
        conn, "org.freedesktop.DisplayManager",
        Gio.BusNameOwnerFlags.NONE, on_name_acquired, on_name_lost)
    print("fake-logind: ready", flush=True)
    GLib.MainLoop().run()
    return 0


if __name__ == "__main__":
    sys.exit(main())
