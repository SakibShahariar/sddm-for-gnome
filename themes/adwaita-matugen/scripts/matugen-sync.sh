#!/usr/bin/env bash
# Sync the Matugen-rendered SDDM theme configuration into the theme dir.
#
# The install is atomic and validated:
#   1. the rendered source is validated before anything is touched;
#   2. the wallpaper copy and the new theme.conf are written to
#      temporary files in the theme dir and renamed into place, so an
#      interrupted run never leaves a truncated theme.conf;
#   3. stale wallpaper.* files (not referenced by the new config) are
#      removed only after the new theme.conf is in place.
#
# Usage: matugen-sync.sh            (uses the default theme dir)
#        SDDM_THEME_DIR=/path matugen-sync.sh
set -euo pipefail

THEME="${SDDM_THEME_DIR:-/usr/share/sddm/themes/adwaita-matugen}"
SRC="${XDG_CONFIG_HOME:-$HOME/.config}/matugen/sddm-theme.conf"

die() { echo "matugen-sync: $*" >&2; exit 1; }

[ -f "$SRC" ] || die "missing $SRC (run matugen first)"
[ -d "$THEME" ] || die "missing theme dir $THEME"
[ -w "$THEME" ] || die "$THEME not writable (see theme README)"

# --- 1. validate the rendered source ---------------------------------
if [ ! -s "$SRC" ]; then
    die "rendered config is empty: $SRC"
fi
grep -q '^\[General\]' "$SRC" || die "invalid rendered config: no [General] section"
for key in surface onSurface onSurfaceVariant primary onPrimary error outline scrim surfaceContainer; do
    grep -qE "^${key}=#[0-9A-Fa-f]{6}$" "$SRC" \
        || die "invalid rendered config: missing or malformed $key"
done

# --- 2. wallpaper: copy atomically only when the referenced file exists
wp="$(sed -n 's/^background=//p' "$SRC" | head -n1)"
bg=""
if [ -n "$wp" ] && [ -f "$wp" ]; then
    bg="wallpaper.${wp##*.}"
    wp_tmp="$(mktemp "$THEME/.${bg}.XXXXXX")"
    trap 'rm -f "$wp_tmp"' EXIT
    cp -f "$wp" "$wp_tmp"
    chmod 644 "$wp_tmp"
    mv -f "$wp_tmp" "$THEME/$bg"
    trap - EXIT
elif [ -n "$wp" ]; then
    echo "matugen-sync: wallpaper $wp not found; keeping gradient fallback" >&2
fi

# --- 3. render + validate the new theme.conf, then rename into place -
conf_tmp="$(mktemp "$THEME/.theme.conf.XXXXXX")"
trap 'rm -f "$conf_tmp"' EXIT
sed "s|^background=.*|background=$bg|" "$SRC" > "$conf_tmp"
chmod 644 "$conf_tmp"
grep -q '^\[General\]' "$conf_tmp" || die "rendered theme.conf failed validation"
grep -qE '^surfaceContainer=#[0-9A-Fa-f]{6}$' "$conf_tmp" || die "rendered theme.conf failed validation"
mv -f "$conf_tmp" "$THEME/theme.conf"
trap - EXIT

# --- 4. stale wallpaper cleanup (only after a successful replace) ---
for f in "$THEME"/wallpaper.*; do
    [ -e "$f" ] || continue
    if [ "$(basename "$f")" != "$bg" ]; then
        rm -f "$f" && echo "matugen-sync: removed stale $(basename "$f")"
    fi
done

echo "matugen-sync: theme.conf updated (wallpaper=${bg:-none})"
