#!/usr/bin/env bash
# Disposable tests for themes/adwaita-matugen/scripts/matugen-sync.sh
set -uo pipefail
T=/tmp/opencode/sync-test
SYNC=/home/sakib/projects/sddm-for-gnome/themes/adwaita-matugen/scripts/matugen-sync.sh
pass=0; fail=0

# Disposable test tree only: the guard refuses anything that is not
# exactly the dedicated directory below /tmp/opencode.
cleanup() {
    case "$T" in
    /tmp/opencode/sync-test) rm -rf -- "$T" ;;
    *) echo "refusing to clean unexpected path: $T" >&2 ;;
    esac
}
trap cleanup EXIT
check() { if eval "$2"; then echo "[PASS] $1"; pass=$((pass+1)); else echo "[FAIL] $1"; fail=$((fail+1)); fi; }

rm -rf /tmp/opencode/sync-test
mkdir -p "$T/theme" "$T/cfg"
cp /home/sakib/projects/sddm-for-gnome/themes/adwaita-matugen/theme.conf "$T/theme/theme.conf"

magick -size 64x64 xc:'#336699' "$T/wp1.png"
magick -size 64x64 xc:'#996633' "$T/wp2.jpg"

cat > "$T/cfg/valid1" <<EOF
[General]
background=$T/wp1.png
surface=#0f1417
onSurface=#dfe3e7
onSurfaceVariant=#c0c8cd
primary=#8bd0ef
onPrimary=#003546
error=#ffb4ab
outline=#40484c
scrim=#000000
surfaceContainer=#1b2023
EOF
sed "s|$T/wp1.png|$T/wp2.jpg|" "$T/cfg/valid1" > "$T/cfg/valid2"
grep -v '^primary=' "$T/cfg/valid1" > "$T/cfg/invalid-nokey"
: > "$T/cfg/empty"
sed "s|$T/wp1.png|$T/does-not-exist.png|" "$T/cfg/valid1" > "$T/cfg/missing-wallpaper"

run() { XDG_CONFIG_HOME="$T/fakehome" SDDM_THEME_DIR="$T/theme" "$SYNC" > "$T/out" 2>&1; echo $?; }

# --- case 1: missing rendered source
mkdir -p "$T/fakehome/matugen"
rc=$(run); check "missing source: non-zero exit" "[ $rc -ne 0 ]"
check "missing source: theme.conf untouched" "cmp -s $T/theme/theme.conf /home/sakib/projects/sddm-for-gnome/themes/adwaita-matugen/theme.conf"

# --- case 2: empty rendered source
cp "$T/cfg/empty" "$T/fakehome/matugen/sddm-theme.conf"
h0=$(sha256sum "$T/theme/theme.conf" | cut -d' ' -f1); rc=$(run)
check "empty source: non-zero exit" "[ $rc -ne 0 ]"
check "empty source: theme.conf untouched" "[ \"$(sha256sum $T/theme/theme.conf | cut -d' ' -f1)\" = \"$h0\" ]"

# --- case 3: invalid (missing palette key)
cp "$T/cfg/invalid-nokey" "$T/fakehome/matugen/sddm-theme.conf"
rc=$(run); check "invalid (no primary): non-zero exit" "[ $rc -ne 0 ]"
check "invalid (no primary): theme.conf untouched" "[ \"$(sha256sum $T/theme/theme.conf | cut -d' ' -f1)\" = \"$h0\" ]"

# --- case 4: valid render + wallpaper copy
cp "$T/cfg/valid1" "$T/fakehome/matugen/sddm-theme.conf"
rc=$(run); check "valid1: exit 0" "[ $rc -eq 0 ]"
check "valid1: background rewritten to local wallpaper" "grep -q '^background=wallpaper.png$' $T/theme/theme.conf"
check "valid1: wallpaper copied" "cmp -s $T/theme/wallpaper.png $T/wp1.png"
check "valid1: palette applied" "grep -q '^surfaceContainer=#1b2023$' $T/theme/theme.conf"

# --- case 5: wallpaper replacement + stale cleanup
cp "$T/cfg/valid2" "$T/fakehome/matugen/sddm-theme.conf"
rc=$(run); check "valid2: exit 0" "[ $rc -eq 0 ]"
check "valid2: background now jpg" "grep -q '^background=wallpaper.jpg$' $T/theme/theme.conf"
check "valid2: new wallpaper present" "[ -f $T/theme/wallpaper.jpg ]"
check "valid2: stale png removed" "[ ! -e $T/theme/wallpaper.png ]"

# --- case 6: wallpaper path missing -> gradient (background empty), stale removed
cp "$T/cfg/missing-wallpaper" "$T/fakehome/matugen/sddm-theme.conf"
rc=$(run); check "missing wallpaper: exit 0" "[ $rc -eq 0 ]"
check "missing wallpaper: background empty (gradient)" "grep -q '^background=$' $T/theme/theme.conf"
check "missing wallpaper: stale jpg removed" "[ ! -e $T/theme/wallpaper.jpg ]"

# --- case 7: interrupted write (mv of theme.conf fails) -> old config intact
cp "$T/cfg/valid1" "$T/fakehome/matugen/sddm-theme.conf"
mkdir -p "$T/stub"
cat > "$T/stub/mv" <<'EOS'
#!/bin/bash
for a in "$@"; do case "$a" in *theme.conf) exit 1;; esac; done
exec /usr/bin/mv "$@"
EOS
chmod +x "$T/stub/mv"
h1=$(sha256sum "$T/theme/theme.conf" | cut -d' ' -f1)
rc=$(PATH="$T/stub:$PATH" XDG_CONFIG_HOME="$T/fakehome" SDDM_THEME_DIR="$T/theme" "$SYNC" > "$T/out" 2>&1; echo $?)
check "interrupted conf rename: non-zero exit" "[ $rc -ne 0 ]"
check "interrupted conf rename: theme.conf unchanged" "[ \"$(sha256sum $T/theme/theme.conf | cut -d' ' -f1)\" = \"$h1\" ]"
check "interrupted conf rename: no temp conf left" "[ -z \"$(find $T/theme -maxdepth 1 -name '.theme.conf.*' -print -quit)\" ]"

# --- case 8: recovery after interrupted write
rc=$(run); check "recovery run: exit 0" "[ $rc -eq 0 ]"
check "recovery run: valid palette" "grep -q '^primary=#8bd0ef$' $T/theme/theme.conf"

echo "=== $pass passed, $fail failed"
