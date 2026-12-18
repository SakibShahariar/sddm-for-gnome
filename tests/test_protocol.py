#!/usr/bin/env python3
"""Protocol/security integration tests for sddm-gnome-compat.

Runs the real daemon binary (built with `make test-build`) against a
private dbus-daemon with a fake logind/SDDM Seat. PAM is exercised via
the worker's compile-time test mode (non-root only; see worker.c) —
real PAM stacks are tested in the VM (see RESEARCH.md §15/§22).

Usage: python3 tests/test_protocol.py
Requires: dbus-daemon, the built ./sddm-gnome-compat (test build).
"""
import os
import pwd
import shutil
import signal
import subprocess
import sys
import tempfile
import time

import gi

gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.environ.get("COMPAT_BIN", os.path.join(ROOT, "sddm-gnome-compat"))
INTEGRATED = os.environ.get("COMPAT_INTEGRATED") == "1"
MANAGER = "org.gnome.DisplayManager.Manager"
MANAGER_PATH = "/org/gnome/DisplayManager/Manager"
FACTORY_PATH = "/org/gnome/DisplayManager/LocalDisplayFactory"
FACTORY = "org.gnome.DisplayManager.LocalDisplayFactory"
VERIFIER = "org.gnome.DisplayManager.UserVerifier"
SESSION_PATH = "/org/gnome/DisplayManager/Session"
USERNAME = pwd.getpwuid(os.getuid()).pw_name

results = []


def check(name, cond, detail=""):
    status = "PASS" if cond else "FAIL"
    results.append((name, bool(cond)))
    print(f"[{status}] {name} {detail}", flush=True)
    return cond


def pump_until(cond, timeout=8.0):
    ctx = GLib.MainContext.default()
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if cond():
            return True
        ctx.iteration(False)
        time.sleep(0.005)
    return cond()


class Client:
    def __init__(self, conn):
        self.conn = conn
        self.signals = []  # (member, params)
        self._sub = conn.signal_subscribe(
            None, VERIFIER, None, SESSION_PATH, None,
            Gio.DBusSignalFlags.NONE, self._on_signal, None)

    def _on_signal(self, conn, sender, path, iface, member, params, data):
        self.signals.append((member, params))

    def call(self, dest, path, iface, method, params=None, reply_type=None,
             timeout_ms=5000):
        return self.conn.call_sync(
            dest, path, iface, method, params, reply_type,
            Gio.DBusCallFlags.NONE, timeout_ms, None)

    def manager(self, method, params=None, reply_type=None):
        return self.call("org.gnome.DisplayManager", MANAGER_PATH,
                         MANAGER, method, params, reply_type)

    def wait_signal(self, member, timeout=8.0, since=0):
        return pump_until(
            lambda: any(m == member for m, _ in self.signals[since:]),
            timeout)

    def count_signal(self, member):
        return sum(1 for m, _ in self.signals if m == member)


def connect_private(address):
    return Gio.DBusConnection.new_for_address_sync(
        address, Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT, None, None)


def error_name(exc):
    return getattr(exc, "name", "") or str(exc)


def child_pids(ppid):
    kids = []
    for name in os.listdir("/proc"):
        if not name.isdigit():
            continue
        try:
            with open(f"/proc/{name}/stat", encoding="utf-8") as fh:
                data = fh.read()
            fields = data[data.rindex(")") + 2:].split()
            if int(fields[1]) == ppid:
                kids.append(int(name))
        except (OSError, ValueError, IndexError):
            continue
    return kids


class Harness:
    def __init__(self):
        self.tmp = tempfile.mkdtemp(prefix="compat-test-")
        self.bus_addr = f"unix:path={self.tmp}/bus"
        self.log_path = f"{self.tmp}/fake-logind.log"
        self.procs = []
        self.daemon = None
        self.daemon_mode = None

    def start_infra(self):
        out = subprocess.check_output(
            ["dbus-daemon", "--session",
             f"--address={self.bus_addr}", "--fork", "--print-pid"],
            text=True)
        self.bus_pid = int(out.strip().splitlines()[-1])
        env = dict(os.environ, DBUS_SYSTEM_BUS_ADDRESS=self.bus_addr,
                   FAKE_UID=str(os.getuid()), FAKE_USERNAME=USERNAME,
                   FAKE_LOGIND_LOG=self.log_path)
        self.env = env
        os.environ["DBUS_SYSTEM_BUS_ADDRESS"] = self.bus_addr
        fake = subprocess.Popen(
            [sys.executable, os.path.join(ROOT, "tests", "fake_logind.py")],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True)
        self.procs.append(fake)
        self.fake = fake
        self.sysconn = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
        self.client = Client(self.sysconn)
        ok = pump_until(lambda: self._name_owned("org.freedesktop.login1"))
        check("infra: fake logind acquired name", ok)

    def _name_owned(self, name):
        try:
            reply = self.client.call(
                "org.freedesktop.DBus", "/org/freedesktop/DBus",
                "org.freedesktop.DBus", "ListNames", None,
                GLib.VariantType("(as)"))
            return name in reply.unpack()[0]
        except GLib.Error:
            return False

    def start_daemon(self, mode, extra_env=None):
        if self.daemon is not None:
            self.stop_daemon()
        runtime = f"{self.tmp}/reauth-{mode}"
        env = dict(self.env, COMPAT_TEST_PAM_MODE=mode,
                   G_MESSAGES_DEBUG="all",
                   COMPAT_BRIDGE_LOG=f"{self.tmp}/bridge.log")
        if extra_env:
            env.update(extra_env)
        proc = subprocess.Popen(
            [BIN, "--runtime-dir", runtime],
            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True)
        self.daemon = proc
        self.daemon_mode = mode
        ok = pump_until(lambda: self._name_owned("org.gnome.DisplayManager"))
        check(f"daemon({mode}): acquired org.gnome.DisplayManager", ok,
              f"rc={proc.poll()}")
        return proc

    def stop_daemon(self):
        if self.daemon is not None:
            self.daemon.terminate()
            try:
                out, _ = self.daemon.communicate(timeout=5)
            except subprocess.TimeoutExpired:
                self.daemon.kill()
                out, _ = self.daemon.communicate(timeout=5)
            if out:
                tail = out.strip().splitlines()[-60:]
                print(f"--- daemon({self.daemon_mode}) log tail ---")
                for line in tail:
                    print("  " + line)
            self.daemon = None

    def log_text(self):
        try:
            with open(self.log_path, encoding="utf-8") as fh:
                return fh.read()
        except OSError:
            return ""

    def clear_log(self):
        try:
            open(self.log_path, "w", encoding="utf-8").close()
        except OSError:
            pass

    def stop_all(self):
        self.stop_daemon()
        for p in self.procs:
            p.terminate()
        for p in self.procs:
            try:
                p.wait(timeout=5)
            except subprocess.TimeoutExpired:
                p.kill()
        try:
            os.kill(self.bus_pid, signal.SIGTERM)
        except (ProcessLookupError, AttributeError):
            pass


def expect_error(fn):
    try:
        fn()
    except GLib.Error as e:
        return e
    return None


def main():
    if not os.path.exists(BIN):
        print("binary missing; run `make test-build` first", file=sys.stderr)
        return 2
    h = Harness()
    h.start_infra()
    c = h.client
    try:
        # --- permit daemon: protocol basics ---
        h.start_daemon("permit")

        reply = c.manager("RegisterSession")
        check("RegisterSession no-op ok", reply is not None)
        reply = c.manager("RegisterDisplay")
        check("RegisterDisplay no-op ok", reply is not None)

        ver = c.call("org.gnome.DisplayManager", MANAGER_PATH,
                     "org.freedesktop.DBus.Properties", "Get",
                     GLib.Variant("(ss)", [MANAGER, "Version"]),
                     GLib.VariantType("(v)"))
        _v = ver.unpack()[0]
        version = _v.unpack() if isinstance(_v, GLib.Variant) else _v
        check("Manager.Version == 3.6.0",
              version == "3.6.0", f"got {version!r}")

        err = expect_error(lambda: c.manager("OpenSession", None,
                                             GLib.VariantType("(s)")))
        check("OpenSession denied", err is not None and
              "AccessDenied" in error_name(err), f"err={err}")

        # Cross-user open request must be denied (username uid != caller).
        err = expect_error(lambda: c.manager(
            "OpenReauthenticationChannel",
            GLib.Variant("(s)", ("root",)), GLib.VariantType("(s)")))
        check("OpenReauth wrong username denied", err is not None and
              "AccessDenied" in error_name(err), f"err={err}")

        # Unknown username denied.
        err = expect_error(lambda: c.manager(
            "OpenReauthenticationChannel",
            GLib.Variant("(s)", ("no-such-user-xyz",)),
            GLib.VariantType("(s)")))
        check("OpenReauth unknown username denied", err is not None,
              f"err={err}")

        # Valid channel + full password flow.
        h.clear_log()
        addr = c.manager("OpenReauthenticationChannel",
                         GLib.Variant("(s)", (USERNAME,)),
                         GLib.VariantType("(s)")).unpack()[0]
        check("OpenReauth returns private address",
              isinstance(addr, str) and addr.startswith("unix:"),
              f"addr={addr[:60]}...")
        # Socket must be owner-only (0600) and owned by the channel user.
        sock_path = addr[len("unix:path="):].split(",")[0]
        st = os.stat(sock_path)
        check("private socket mode 0600 owned by caller uid",
              (st.st_mode & 0o777) == 0o600 and st.st_uid == os.getuid(),
              f"mode={oct(st.st_mode & 0o777)} uid={st.st_uid}")
        pconn = connect_private(addr)
        pc = Client(pconn)
        check("private connection accepted from owner pid", pconn is not None)

        # Same-uid race: another process (different pid) must be rejected.
        race_code = (
            "import gi,sys\n"
            "gi.require_version('Gio','2.0')\n"
            "from gi.repository import Gio,GLib\n"
            "try:\n"
            " c=Gio.DBusConnection.new_for_address_sync(sys.argv[1],"
            " Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT,None,None)\n"
            " c.call_sync(None,'/org/gnome/DisplayManager/Session',"
            "'org.gnome.DisplayManager.UserVerifier',"
            "'BeginVerificationForUser',GLib.Variant('(ss)',"
            "('gdm-password',sys.argv[2])),None,Gio.DBusCallFlags.NONE,"
            "3000,None)\n"
            " print('RACE_ACCEPTED')\n"
            "except Exception as e:\n"
            " print('RACE_REJECTED',e)\n"
        )
        race = subprocess.run([sys.executable, "-c", race_code, addr, USERNAME],
                              capture_output=True, text=True, timeout=20)
        check("same-uid different-pid private connection rejected",
              "RACE_REJECTED" in race.stdout,
              f"out={race.stdout.strip()[:160]}")

        # Cross-UID race: root bypasses fs perms (0600) but the daemon's
        # peer-credential observer must still reject uid 0.
        if shutil.which("doas") is None:
            print("[SKIP] different-uid (root) test: doas unavailable")
        else:
            race_root = subprocess.run(
                ["doas", sys.executable, "-c", race_code, addr, USERNAME],
                capture_output=True, text=True, timeout=20)
            check("different-uid (root) private connection rejected",
                  "RACE_REJECTED" in race_root.stdout,
                  f"out={(race_root.stdout + race_root.stderr).strip()[:160]}")

        # Extension negotiation accepted.
        pc.call(None, SESSION_PATH, VERIFIER, "EnableExtensions",
                GLib.Variant("(as)", ([
                    "org.gnome.DisplayManager.UserVerifier.ChoiceList",
                    "org.gnome.DisplayManager.UserVerifier.CustomJSON"],)),
                None)
        check("EnableExtensions accepted", True)

        # Bogus services denied before any conversation starts.
        err = expect_error(lambda: pc.call(
            None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
            GLib.Variant("(ss)", ("gdm-autologin", USERNAME)),
            None))
        check("daemon-only service denied", err is not None and
              "AccessDenied" in error_name(err), f"err={err}")
        err = expect_error(lambda: pc.call(
            None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
            GLib.Variant("(ss)", ("../../etc/passwd", USERNAME)),
            None))
        check("path-like service denied", err is not None, f"err={err}")
        err = expect_error(lambda: pc.call(
            None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
            GLib.Variant("(ss)", ("gdm-smartcard", USERNAME)),
            None))
        check("smartcard reports ServiceUnavailable error", err is not None and
              "ServiceUnavailable" in error_name(err), f"err={err}")
        err = expect_error(lambda: pc.call(
            None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
            GLib.Variant("(ss)", ("gdm-password", "root")),
            None))
        check("cross-username BeginVerification denied", err is not None and
              "AccessDenied" in error_name(err), f"err={err}")

        # Happy path.
        since = len(pc.signals)
        pc.call(None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
                GLib.Variant("(ss)", ("gdm-password", USERNAME)),
                None)
        check("ConversationStarted signal",
              pc.wait_signal("ConversationStarted", since=since))
        check("SecretInfoQuery signal",
              pc.wait_signal("SecretInfoQuery", since=since))
        pc.call(None, SESSION_PATH, VERIFIER, "AnswerQuery",
                GLib.Variant("(ss)", ("gdm-password", "hunter2")),
                None)
        check("VerificationComplete signal",
              pc.wait_signal("VerificationComplete", since=since))
        ok = pump_until(lambda: "UNLOCK 2" in h.log_text(), timeout=5)
        check("logind UnlockSession called after success", ok,
              f"log={h.log_text()!r}")

        # Cancel path on a fresh channel.
        addr = c.manager("OpenReauthenticationChannel",
                         GLib.Variant("(s)", (USERNAME,)),
                         GLib.VariantType("(s)")).unpack()[0]
        pconn2 = connect_private(addr)
        pc2 = Client(pconn2)
        pc2.call(None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
                 GLib.Variant("(ss)", ("gdm-password", USERNAME)),
                 None)
        check("cancel-flow: prompt received",
              pc2.wait_signal("SecretInfoQuery"))
        pc2.call(None, SESSION_PATH, VERIFIER, "Cancel", None,
                 None)
        check("ConversationStopped after Cancel",
              pc2.wait_signal("ConversationStopped"))
        if INTEGRATED:
            # Helper termination is async (SIGTERM handler defers
            # while blocked in a synchronous socket read; bounded by
            # Auth::stopAsync's 5 s kill). Conversation is already
            # detached GLib-side; poll for process exit up to 6.5 s.
            ok_leak = pump_until(lambda: child_pids(h.daemon.pid) == [],
                                 timeout=6.5)
            check("no worker leaked after Cancel (integrated grace)",
                  ok_leak, f"children={child_pids(h.daemon.pid)}")
        else:
            time.sleep(0.3)
            check("no worker leaked after Cancel",
                  child_pids(h.daemon.pid) == [],
                  f"children={child_pids(h.daemon.pid)}")
        # Channel must still be usable after cancel.
        since2 = len(pc2.signals)
        pc2.call(None, SESSION_PATH, VERIFIER,
                 "BeginVerificationForUser",
                 GLib.Variant("(ss)", ("gdm-password", USERNAME)),
                 None)
        check("re-begin after Cancel prompts again",
              pc2.wait_signal("SecretInfoQuery", since=since2))

        # Disconnect mid-conversation cleans up the worker.
        pconn2.close_sync(None)
        if INTEGRATED:
            ok_leak = pump_until(lambda: child_pids(h.daemon.pid) == [],
                                 timeout=6.5)
            check("no worker leaked after client disconnect "
                  "(integrated grace)", ok_leak,
                  f"children={child_pids(h.daemon.pid)}")
        else:
            time.sleep(0.5)
            check("no worker leaked after client disconnect",
                  child_pids(h.daemon.pid) == [],
                  f"children={child_pids(h.daemon.pid)}")

        # CreateTransientDisplay via fake SDDM.
        h.clear_log()
        reply = c.call("org.gnome.DisplayManager", FACTORY_PATH, FACTORY,
                       "CreateTransientDisplay", None,
                       GLib.VariantType("(o)"))
        disp = reply.unpack()[0]
        check("CreateTransientDisplay returns object path",
              isinstance(disp, str) and disp.startswith(
                  "/org/gnome/DisplayManager/Displays/"),
              f"disp={disp}")
        ok = pump_until(lambda: "SWITCH_GREETER" in h.log_text(), timeout=5)
        check("SDDM SwitchToGreeter invoked", ok)

        if INTEGRATED:
            # --- Issue #9: factory completion semantics (integrated) ---
            # Failure propagates as a D-Bus error.
            h.start_daemon("permit", {"COMPAT_TEST_DISPLAY_MODE": "fail"})
            err = expect_error(lambda: c.call(
                "org.gnome.DisplayManager", FACTORY_PATH, FACTORY,
                "CreateTransientDisplay", None, GLib.VariantType("(o)")))
            check("CreateTransientDisplay failure propagates", err is not None,
                  f"err={err}")

            # Timeout, then a late completion must not reply or register a stub.
            h.start_daemon("permit", {"COMPAT_TEST_DISPLAY_MODE": "late",
                                      "COMPAT_DISPLAY_TIMEOUT_SEC": "1"})
            err = expect_error(lambda: c.call(
                "org.gnome.DisplayManager", FACTORY_PATH, FACTORY,
                "CreateTransientDisplay", None, GLib.VariantType("(o)")))
            check("CreateTransientDisplay times out", err is not None, f"err={err}")
            time.sleep(4.5)  # late success fires at 5 s, well after the 1 s timeout
            err = expect_error(lambda: c.call(
                "org.gnome.DisplayManager",
                "/org/gnome/DisplayManager/Displays/seat0_test",
                "org.gnome.DisplayManager.Display", "GetId", None,
                GLib.VariantType("(s)")))
            check("no display stub after timeout", err is not None, f"err={err}")

            # Concurrent callers share one creation and one path.
            h.start_daemon("permit", {"COMPAT_TEST_DISPLAY_MODE": "slow"})
            h.clear_log()
            import threading
            oc = Client(Gio.bus_get_sync(Gio.BusType.SYSTEM, None))
            shared = []

            def _factory_call(client):
                shared.append(client.call(
                    "org.gnome.DisplayManager", FACTORY_PATH, FACTORY,
                    "CreateTransientDisplay", None,
                    GLib.VariantType("(o)")).unpack()[0])

            th = threading.Thread(target=_factory_call, args=(oc,))
            th.start()
            time.sleep(0.2)
            first = c.call("org.gnome.DisplayManager", FACTORY_PATH, FACTORY,
                           "CreateTransientDisplay", None,
                           GLib.VariantType("(o)")).unpack()[0]
            th.join()
            check("concurrent factory callers share one display",
                  len(shared) == 1 and shared[0] == first, f"{first} {shared}")
            check("concurrent factory callers share one creation",
                  h.log_text().count("SWITCH_GREETER") == 1,
                  h.log_text()[-120:])

            # A vanished caller cancels its pending factory request.
            h.start_daemon("permit", {"COMPAT_TEST_DISPLAY_MODE": "never"})
            bridge_log = f"{h.tmp}/bridge.log"
            open(bridge_log, "w").close()
            vanish_code = (
                "import gi,time\n"
                "gi.require_version('Gio','2.0')\n"
                "from gi.repository import Gio,GLib\n"
                "c=Gio.bus_get_sync(Gio.BusType.SYSTEM,None)\n"
                "c.call('org.gnome.DisplayManager',"
                "'/org/gnome/DisplayManager/LocalDisplayFactory',"
                "'org.gnome.DisplayManager.LocalDisplayFactory',"
                "'CreateTransientDisplay',None,GLib.VariantType('(o)'),"
                "Gio.DBusCallFlags.NONE,-1,None,lambda *a: None)\n"
                "time.sleep(0.3)\n"
            )
            subprocess.run([sys.executable, "-c", vanish_code],
                           check=False, timeout=15)
            time.sleep(1.0)
            blog = (open(bridge_log, encoding="utf-8").read()
                    if os.path.exists(bridge_log) else "")
            check("vanished caller cancels factory request",
                  blog.count("CANCEL") == 1, blog[-120:])

            # One of two callers disconnects: creation must continue.
            h.start_daemon("permit", {"COMPAT_TEST_DISPLAY_MODE": "slow"})
            open(bridge_log, "w").close()
            partial = subprocess.Popen([sys.executable, "-c", vanish_code])
            time.sleep(0.15)
            one_path = c.call(
                "org.gnome.DisplayManager", FACTORY_PATH, FACTORY,
                "CreateTransientDisplay", None,
                GLib.VariantType("(o)")).unpack()[0]
            partial.wait(timeout=10)
            time.sleep(0.2)
            blog = (open(bridge_log, encoding="utf-8").read()
                    if os.path.exists(bridge_log) else "")
            check("one of multiple vanished callers keeps creation",
                  one_path.startswith("/org/gnome/DisplayManager/Displays/")
                  and "CANCEL" not in blog, f"path={one_path} blog={blog[-80:]}")

        # OpenSession already covered; deny daemon: wrong password path.
        # Short failure window so the cross-channel rate-limit recovery
        # path can be exercised without waiting 120 s.
        h.start_daemon("deny", {"COMPAT_FAIL_LIMIT": "3",
                                "COMPAT_FAIL_WINDOW_SEC": "10"})
        h.clear_log()
        addr = c.manager("OpenReauthenticationChannel",
                         GLib.Variant("(s)", (USERNAME,)),
                         GLib.VariantType("(s)")).unpack()[0]
        pconn = connect_private(addr)
        pc = Client(pconn)
        pc.call(None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
                GLib.Variant("(ss)", ("gdm-password", USERNAME)),
                None)
        check("deny: prompt received", pc.wait_signal("SecretInfoQuery"))
        pc.call(None, SESSION_PATH, VERIFIER, "AnswerQuery",
                GLib.Variant("(ss)", ("gdm-password", "wrong")),
                None)
        check("deny: VerificationFailed signal",
              pc.wait_signal("VerificationFailed"))
        check("deny: ConversationStopped signal",
              pc.wait_signal("ConversationStopped"))
        time.sleep(0.5)
        check("deny: logind UnlockSession NOT called",
              "UNLOCK" not in h.log_text(), f"log={h.log_text()!r}")
        # Retry on same channel must be possible.
        since = len(pc.signals)
        pc.call(None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
                GLib.Variant("(ss)", ("gdm-password", USERNAME)),
                None)
        check("deny: retry on same channel prompts again",
              pc.wait_signal("SecretInfoQuery", since=since))
        pc.call(None, SESSION_PATH, VERIFIER, "Cancel", None,
                 None)

        # Cross-channel failure accounting: failures so far = 1 (plus
        # the cancelled retry, which must not count). Two more failures
        # on the same channel reach the limit of 3; the *next* Begin —
        # even on a brand-new channel — must be refused without PAM.
        for attempt in (2, 3):
            since = len(pc.signals)
            pc.call(None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
                    GLib.Variant("(ss)", ("gdm-password", USERNAME)),
                    None)
            check(f"deny: failure #{attempt} prompt received",
                  pc.wait_signal("SecretInfoQuery", since=since))
            pc.call(None, SESSION_PATH, VERIFIER, "AnswerQuery",
                    GLib.Variant("(ss)", ("gdm-password", "wrong")),
                    None)
            check(f"deny: failure #{attempt} rejected",
                  pc.wait_signal("VerificationFailed", since=since))

        err = expect_error(lambda: pc.call(
            None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
            GLib.Variant("(ss)", ("gdm-password", USERNAME)),
            None))
        check("deny: cross-channel fail limit blocks next Begin",
              err is not None and
              "too many failed authentication attempts" in error_name(err),
              f"err={err}")
        time.sleep(10.5)
        since = len(pc.signals)
        pc.call(None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
                GLib.Variant("(ss)", ("gdm-password", USERNAME)),
                None)
        check("deny: Begin works again after window (recovery)",
              pc.wait_signal("SecretInfoQuery", since=since))
        pc.call(None, SESSION_PATH, VERIFIER, "Cancel", None, None)

        # --- Staggered-timestamp pruning regression ---
        # Failures are spaced through the window so they expire one at
        # a time (window=6s, limit=3): F1@T, F2@T+2, F3@T+4 fill the
        # limit; at T+6.6 only F1 has expired; at T+8.6 F2 has too;
        # at T+10.6 F3 has too. The old remove_index_fast() pruning
        # swapped the newest timestamp to the front and then stopped,
        # so from T+8.6 on, expired entries stayed counted and Begin
        # was wrongly refused. Absolute sleep targets keep the
        # schedule (and >=0.5s margins from each expiry boundary)
        # robust against per-call latency.
        h.start_daemon("deny", {"COMPAT_FAIL_LIMIT": "3",
                                "COMPAT_FAIL_WINDOW_SEC": "6"})

        def open_client():
            addr_ = c.manager(
                "OpenReauthenticationChannel",
                GLib.Variant("(s)", (USERNAME,)),
                GLib.VariantType("(s)")).unpack()[0]
            return Client(connect_private(addr_))

        def fail_once(client, label):
            since_ = len(client.signals)
            try:
                client.call(None, SESSION_PATH, VERIFIER,
                            "BeginVerificationForUser",
                            GLib.Variant("(ss)",
                                         ("gdm-password", USERNAME)),
                            None)
            except GLib.Error as e:
                check(label, False, f"Begin refused: {e}")
                return time.monotonic()
            ok_prompt = client.wait_signal("SecretInfoQuery", since=since_)
            t_answer = time.monotonic()
            client.call(None, SESSION_PATH, VERIFIER, "AnswerQuery",
                        GLib.Variant("(ss)", ("gdm-password", "wrong")),
                        None)
            ok_fail = client.wait_signal("VerificationFailed", since=since_)
            check(label, ok_prompt and ok_fail,
                  f"prompt={ok_prompt} failed={ok_fail}")
            return t_answer

        def begin_blocked(client, label):
            err_ = expect_error(lambda: client.call(
                None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
                GLib.Variant("(ss)", ("gdm-password", USERNAME)), None))
            check(label, err_ is not None and
                  "too many failed authentication attempts" in
                  error_name(err_), f"err={err_}")

        def sleep_until(t):
            remaining = t - time.monotonic()
            if remaining > 0:
                time.sleep(remaining)

        stag = open_client()
        t0 = fail_once(stag, "staggered: failure #1 at T")
        sleep_until(t0 + 2.0)
        stag = open_client()
        fail_once(stag, "staggered: failure #2 at T+2")
        sleep_until(t0 + 4.0)
        stag = open_client()
        fail_once(stag, "staggered: failure #3 at T+4")
        begin_blocked(stag,
                      "staggered: 3 failures counted, Begin blocked at T+4")
        sleep_until(t0 + 6.6)
        stag = open_client()
        fail_once(stag,
                  "staggered: only #1 expired at T+6.6, Begin allowed (#4)")
        sleep_until(t0 + 8.6)
        stag = open_client()
        fail_once(stag,
                  "staggered: #2 expired at T+8.6, Begin allowed (#5)")
        begin_blocked(stag,
                      "staggered: recent #3+#4+#5 still counted, blocked")
        sleep_until(t0 + 10.6)
        stag = open_client()
        fail_once(stag,
                  "staggered: #3 expired at T+10.6, Begin allowed (#6)")
        begin_blocked(stag, "staggered: Begin blocked after #6")
        sleep_until(t0 + 17.0)
        stag = open_client()
        since_s = len(stag.signals)
        stag.call(None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
                  GLib.Variant("(ss)", ("gdm-password", USERNAME)), None)
        check("staggered: all failures expired by T+17, Begin allowed",
              stag.wait_signal("SecretInfoQuery", since=since_s))
        stag.call(None, SESSION_PATH, VERIFIER, "Cancel", None, None)

        # --- Channel-creation limiter recovery ---
        # Same prune helper as failure limiting; window shortened to
        # 3s via COMPAT_RATE_WINDOW_SEC so recovery is testable.
        # All 10 timestamps expire together here; the staggered
        # expiry ordering is covered by the failure-window test
        # above (both limiters share prune_timestamps()).
        h.start_daemon("permit", {"COMPAT_RATE_WINDOW_SEC": "3"})
        opened = 0
        rate_err = None
        for _i in range(10):
            try:
                c.manager("OpenReauthenticationChannel",
                          GLib.Variant("(s)", (USERNAME,)),
                          GLib.VariantType("(s)"))
                opened += 1
            except GLib.Error as e:
                rate_err = e
                break
        check("rate: first 10 channel creations allowed",
              opened == 10, f"opened={opened} err={rate_err}")
        err = expect_error(lambda: c.manager(
            "OpenReauthenticationChannel",
            GLib.Variant("(s)", (USERNAME,)), GLib.VariantType("(s)")))
        check("rate: 11th channel creation blocked", err is not None and
              "too many reauthentication channels" in error_name(err),
              f"err={err}")
        time.sleep(3.4)
        err = expect_error(lambda: c.manager(
            "OpenReauthenticationChannel",
            GLib.Variant("(s)", (USERNAME,)), GLib.VariantType("(s)")))
        check("rate: channel creation recovers after window expiry",
              err is None, f"err={err}")

        # Unavailable daemon mode.
        h.start_daemon("unavailable")
        addr = c.manager("OpenReauthenticationChannel",
                         GLib.Variant("(s)", (USERNAME,)),
                         GLib.VariantType("(s)")).unpack()[0]
        pconn = connect_private(addr)
        pc = Client(pconn)
        pc.call(None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
                GLib.Variant("(ss)", ("gdm-password", USERNAME)),
                None)
        check("unavailable: ServiceUnavailable signal",
              pc.wait_signal("ServiceUnavailable"))

        # --- Kill -9 mid-conversation: worker must die with daemon
        # (PDEATHSIG), stale socket must be cleaned at next startup.
        h.start_daemon("permit")
        addr = c.manager("OpenReauthenticationChannel",
                         GLib.Variant("(s)", (USERNAME,)),
                         GLib.VariantType("(s)")).unpack()[0]
        stale_path = addr[len("unix:path="):].split(",")[0]
        pconn = connect_private(addr)
        pc = Client(pconn)
        pc.call(None, SESSION_PATH, VERIFIER, "BeginVerificationForUser",
                GLib.Variant("(ss)", ("gdm-password", USERNAME)), None)
        check("kill9 setup: prompt received",
              pc.wait_signal("SecretInfoQuery"))
        daemon_pid = h.daemon.pid
        h.daemon.kill()  # SIGKILL
        h.daemon.wait(timeout=5)
        h.daemon = None
        time.sleep(1.0)

        def worker_pids():
            out = []
            for name in os.listdir("/proc"):
                if not name.isdigit():
                    continue
                try:
                    with open(f"/proc/{name}/cmdline", "rb") as fh:
                        cmd = fh.read()
                    if b"--worker" in cmd and b"sddm-gnome-compat" in cmd:
                        out.append(int(name))
                except OSError:
                    continue
            return out

        check("kill9: no worker processes survive daemon SIGKILL",
              worker_pids() == [], f"workers={worker_pids()}")
        check("kill9: stale socket file remains after SIGKILL",
              os.path.exists(stale_path), stale_path)

        h.start_daemon("permit")
        time.sleep(0.5)
        check("kill9: stale socket cleaned at daemon restart",
              not os.path.exists(stale_path), stale_path)
        addr2 = c.manager("OpenReauthenticationChannel",
                          GLib.Variant("(s)", (USERNAME,)),
                          GLib.VariantType("(s)")).unpack()[0]
        check("kill9: new channel works after restart",
              isinstance(addr2, str) and addr2.startswith("unix:"))
        pconn2 = connect_private(addr2)
        pconn2.close_sync(None)

        # --- Socket permission failure must fail closed ---
        # Test-build-only fault injection (COMPAT_TESTING): simulate
        # chown/chmod failure on the private socket. The daemon must
        # refuse to return an address, unlink the socket, and stay
        # alive/serviceable. (Production binary has no such env hook.)
        for fail_kind in ("chown", "chmod"):
            h.start_daemon("permit",
                           {"COMPAT_TEST_SOCKET_PERM_FAIL": fail_kind})
            err = expect_error(lambda: c.manager(
                "OpenReauthenticationChannel",
                GLib.Variant("(s)", (USERNAME,)),
                GLib.VariantType("(s)")))
            check(f"socket-perm({fail_kind}): creation fails closed",
                  err is not None and
                  "could not secure reauthentication channel" in
                  error_name(err), f"err={err}")
            leftovers = [n for n in os.listdir(f"{h.tmp}/reauth-permit")
                         if n.startswith("dbus-")]
            check(f"socket-perm({fail_kind}): no socket left behind",
                  leftovers == [], f"left={leftovers}")
        h.start_daemon("permit")
        addr_ok = c.manager(
            "OpenReauthenticationChannel",
            GLib.Variant("(s)", (USERNAME,)),
            GLib.VariantType("(s)")).unpack()[0]
        check("socket-perm: normal channel works after fail-closed "
              "rejections",
              isinstance(addr_ok, str) and addr_ok.startswith("unix:"))

        # Integrated-only: GLib->Qt bridge events delivered on the Qt
        # main thread (written by the test host's bridge logger).
        if INTEGRATED:
            try:
                with open(f"{h.tmp}/bridge.log", encoding="utf-8") as fh:
                    blog = fh.read()
            except OSError:
                blog = ""
            check("integrated: bridge name-acquired on Qt main thread",
                  "name-acquired" in blog and "mainthread=1" in blog,
                  f"blog={blog[:200]!r}")
            check("integrated: bridge channel-opened on Qt main thread",
                  "channel-opened" in blog and "mainthread=1" in blog,
                  f"blog={blog[:200]!r}")
    finally:
        h.stop_all()

    failed = [n for n, ok in results if not ok]
    print(f"\n{len(results) - len(failed)}/{len(results)} checks passed")
    if failed:
        print("FAILED:", ", ".join(failed))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
