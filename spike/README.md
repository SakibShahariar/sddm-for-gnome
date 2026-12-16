# Stage 2 Spike — Reproduction Instructions

Throwaway prototypes only (not installed, not shipped). All runs were
performed in the disposable Fedora 45 VM (`~/vm/sddm-lock-test`, user
`sakib`); nothing here installs on the physical host.

## Dependencies (VM only)

```bash
sudo dnf install -y cmake gcc-c++ qt6-qtbase-devel dbus-devel glib2-devel python3-gobject pkgconfig
```

## Option 1 — QtDBus-native (`qt-native/`)

```bash
cmake -S qt-native -B qt-native/build && cmake --build qt-native/build
cd qt-native
rm -f /tmp/spike-qt.sock /tmp/spike-qt-expected
nohup ./build/spike-qt-server > server.log 2>&1 &
sleep 2
./build/spike-qt-client          # legit: expect ACCEPT + REPLY echo:hello
./build/spike-qt-client --wrong  # wrong pid: expect REJECT + Disconnected
cat server.log                   # SPIKE-SERVER lines: peer pid/uid/starttime
pkill spike-qt-server || kill %1
```

Key APIs exercised: `QDBusServer::newConnection`,
`QDBusConnection::internalPointer()` → `DBusConnection*` →
`dbus_connection_get_unix_fd()` → `getsockopt(SO_PEERCRED)` + `/proc` starttime.

## Option 2 — Embedded GLib (`embedded-glib/`)

```bash
cmake -S embedded-glib -B embedded-glib/build && cmake --build embedded-glib/build
cd embedded-glib
bash run-tests.sh   # 3 cycles: seq client, 8 legit + 2 wrong concurrent,
                    # SIGTERM clean shutdown, socket unlink, thread join,
                    # no leftover processes/sockets. Prints [SPIKE] lines.
```

Manual single run:

```bash
rm -rf /tmp/spike-glib
setsid ./build/spike-embedded-server > server.log 2>&1 < /dev/null &
sleep 3; grep -oE 'unix:path=[^ ]+' server.log | head -n1 > /tmp/spike-glib-address
python3 client.py            # legit -> REPLY echo:hello
python3 client.py --wrong    # wrong pid -> CONNECT-ERROR (auth-time reject)
python3 concurrent_clients.py        # 8 legit + 2 wrong in parallel
kill -TERM <serverpid>       # expect: loop exited, shutdown unlink, thread joined
ls /tmp/spike-glib/dbus-*    # expect: no such file
```

## Option 3 — Supervised helper (`supervised-helper/`)

Needs the production compat binary at `/usr/libexec/sddm-gnome-compat`
in the VM (manual install per RESEARCH.md Phase 3) and the systemd
instance stopped:

```bash
cmake -S supervised-helper -B supervised-helper/build && cmake --build supervised-helper/build
sudo systemctl stop sddm-gnome-compat
sudo ./supervised-helper/build/spike-launcher /usr/libexec/sddm-gnome-compat &
# launcher.log: child started, name-owned=1; verify:
busctl --system get-property org.gnome.DisplayManager \
  /org/gnome/DisplayManager/Manager org.gnome.DisplayManager.Manager Version
sudo kill -9 $(cat /tmp/spike-launcher-child.pid)   # expect auto-restart, name re-owned
sudo kill -TERM <launcher-pid>                      # KNOWN FLAW: child orphaned (see SPIKE.md)
sudo kill -9 $(cat /tmp/spike-launcher-child.pid)   # manual cleanup of the orphan
sudo systemctl start sddm-gnome-compat              # restore VM state
```

## Reading the results

`SPIKE.md` is the comparison + recommendation. Prototype success shows
feasibility on one Qt/GLib build; it is not production readiness —
especially Option 1's reliance on the undocumented `internalPointer()`.
