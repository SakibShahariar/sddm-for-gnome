#!/bin/bash
# Hardening matrix for the embedded-GLib spike prototype.
# Per cycle: clean start -> sequential client -> concurrent clients
# (8 legit + 2 wrong-pid) -> SIGTERM clean shutdown -> socket removed
# -> no leftover processes. 3 cycles. Run inside the spare VM with:
#   cmake -S . -B build && cmake --build build
#   bash run-tests.sh
set -u
cd "$(dirname "$0")"
PASS=0; FAIL=0
note() { echo "[SPIKE] $*"; }

for cycle in 1 2 3; do
    note "=== CYCLE $cycle start ==="
    rm -rf /tmp/spike-glib /tmp/spike-glib-address
    setsid ./build/spike-embedded-server > "server-cycle$cycle.log" 2>&1 < /dev/null &
    SRVPID=$!
    # wait for listening line
    ok=0
    for i in $(seq 1 20); do
        if grep -q "listening" "server-cycle$cycle.log" 2>/dev/null; then ok=1; break; fi
        sleep 0.5
    done
    if [ $ok -ne 1 ]; then note "CYCLE $cycle FAIL no listening"; cat "server-cycle$cycle.log"; FAIL=$((FAIL+1)); kill -9 $SRVPID 2>/dev/null; continue; fi
    grep -oE "unix:path=[^ ]+" "server-cycle$cycle.log" | head -n 1 > /tmp/spike-glib-address
    note "cycle $cycle server pid=$SRVPID addr=$(cat /tmp/spike-glib-address)"
    sleep 2
    cpu=$(ps -o %cpu= -p $SRVPID 2>/dev/null | tr -d ' ')
    note "cycle $cycle server cpu%=$cpu (spin check, expect low)"

    timeout 25 python3 client.py; seq_rc=$?
    note "cycle $cycle sequential client rc=$seq_rc"

    timeout 90 python3 concurrent_clients.py; conc_rc=$?
    note "cycle $cycle concurrent rc=$conc_rc"

    # Clean shutdown via SIGTERM (sigwait watcher -> Qt quit -> wakeup)
    kill -TERM $SRVPID
    exited=0
    for i in $(seq 1 10); do
        kill -0 $SRVPID 2>/dev/null || { exited=1; break; }
        sleep 1
    done
    if [ $exited -eq 1 ]; then shut="clean-exit"; else shut="STILL-RUNNING"; kill -9 $SRVPID; fi
    sleep 1
    leftovers=$(pgrep -x spike-embedded 2>/dev/null | wc -l)
    socks=$(ls /tmp/spike-glib/dbus-* 2>/dev/null | wc -l)
    joined=$(grep -c "thread joined" "server-cycle$cycle.log")
    unlinked=$(grep -c "shutdown unlink" "server-cycle$cycle.log")
    heartbeats=$(grep -c "Qt-heartbeat" "server-cycle$cycle.log")
    memuse=$(free -m | awk '/^Mem:/ {print $3}')
    note "cycle $cycle shutdown=$shut leftovers=$leftovers sockets_left=$socks joined_lines=$joined unlink_lines=$unlinked heartbeats=$heartbeats memused_mb=$memuse"
    if [ "$seq_rc" = 0 ] && [ "$conc_rc" = 0 ] && [ "$shut" = "clean-exit" ] && [ "$leftovers" = 0 ] && [ "$socks" = 0 ] && [ "$joined" -ge 1 ] && [ "$heartbeats" -ge 1 ]; then
        note "CYCLE $cycle PASS"; PASS=$((PASS+1))
    else
        note "CYCLE $cycle FAIL seq=$seq_rc conc=$conc_rc shut=$shut leftovers=$leftovers socks=$socks joined=$joined"
        FAIL=$((FAIL+1))
    fi
    echo "--- server-cycle$cycle.log ---"
    grep -v heartbeat "server-cycle$cycle.log" | tail -n 40
    echo "--- end cycle $cycle log ---"
    sync
done
note "RESULT cycles_pass=$PASS cycles_fail=$FAIL"
[ $FAIL -eq 0 ]
