#!/usr/bin/env python3
# WARNING: never rename this file to concurrent.py - it shadows the
# stdlib `concurrent` package for every client.py in this directory
# (script dir is sys.path[0] on import of gi/asyncio), causing recursive
# subprocess spawning. That bug fork-bombed the spike VM (guest OOM).
"""Concurrent bridging test: 8 legitimate clients and 2 wrong-pid
clients run in parallel against the embedded-glib spike server.
Legit clients must all get echo replies; wrong clients must fail."""
import subprocess
import sys

HERE = __file__.rsplit("/", 1)[0]


def run(args):
    proc = subprocess.run(
        [sys.executable, f"{HERE}/client.py"] + args,
        capture_output=True, text=True, timeout=30)
    return proc.returncode, (proc.stdout + proc.stderr).strip()


procs = []
jobs = [([""], 0)] * 0
pending = []
for i in range(8):
    pending.append(([], 0, f"legit-{i}"))
for i in range(2):
    pending.append((["--wrong"], 4, f"wrong-{i}"))

# Launch all at once, then collect.
started = []
for args, _want, label in pending:
    p = subprocess.Popen(
        [sys.executable, f"{HERE}/client.py"] + args,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    started.append((p, label))

ok = True
for p, label in started:
    out, _ = p.communicate(timeout=90)
    want_ok = label.startswith("legit")
    passed = (p.returncode == 0) if want_ok else (p.returncode != 0)
    print(f"[{'PASS' if passed else 'FAIL'}] concurrent {label} rc={p.returncode}")
    print("   " + out.strip().splitlines()[-1] if out.strip() else "   (no output)")
    ok = ok and passed

print("CONCURRENT-RESULT", "PASS" if ok else "FAIL")
sys.exit(0 if ok else 1)
