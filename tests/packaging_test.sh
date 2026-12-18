#!/bin/sh
# Packaging identity checks for the GNOME Wayland-primary target
# (Phase 1, issue #14): the X11 greeter subpackage is no longer shipped
# and existing installations are upgraded via Obsoletes/Provides.
set -eu

SPEC=fork/sddm-gnome-fork.spec
fail() { echo "FAIL: $*" >&2; exit 1; }

if grep -qE '^%package x11' "$SPEC"; then
    fail "x11 subpackage is still present"
fi
if grep -qE '^Source16:' "$SPEC"; then
    fail "x11 greeter source is still referenced"
fi
if grep -qE '^Requires: +xorg-x11-xinit' "$SPEC"; then
    fail "unnecessary xorg-x11-xinit dependency is still present"
fi
if [ -e fork/sources/sddm-x11.conf ]; then
    fail "unused x11 greeter config is still shipped in sources"
fi
if ! grep -qE '^Obsoletes: +sddm-gnome-fork-x11 < ' "$SPEC"; then
    fail "missing Obsoletes for the dropped x11 subpackage"
fi
if ! grep -qE '^Provides: +sddm-gnome-fork-x11 = ' "$SPEC"; then
    fail "missing Provides for the dropped x11 subpackage"
fi
# Wayland path must stay intact.
if ! grep -qE '^Requires: +weston' "$SPEC"; then
    fail "weston dependency missing from the Wayland greeter package"
fi
if ! grep -qE '^Provides: sddm-greeter-displayserver' "$SPEC"; then
    fail "sddm-greeter-displayserver provide missing"
fi

echo "packaging checks passed"
