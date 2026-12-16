#!/bin/bash
# Generate the patched source tree (pristine tarball + Fedora patch
# series in spec order) under fork/work/src for inspection/development.
# Generated output is gitignored; patches/fork/ changes (later stages)
# are applied on top by the build spec, not here.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DEST="$HERE/work/src"

# Order must match Patch0,1,2,3,11,101,103,104,105 in the spec.
PATCHES=(
    228778c2b4b7e26db1e1d69fe484ed75c5791c3a.patch
    sddm-PR1876.patch
    sddm-0.21.0-fix-restart-greeter-when-helper-is-in-a-wrong-state.patch
    sddm-service-conflicts-with-kmsconvt-ttyX.patch
    0001-Delay-for-logind-and-fallback-to-seat0.patch
    sddm-0.20.0-fedora_config.patch
    sddm-0.18.0-environment_file.patch
    sddm-rpmostree-tmpfiles-hack.patch
    sddm-0.21.0-qt6greeter.patch
)

rm -rf "$DEST"
mkdir -p "$DEST"
tar -xzf "$HERE/sources/sddm-0.21.0.tar.gz" -C "$DEST" --strip-components=1
for p in "${PATCHES[@]}"; do
    echo "applying $p"
    patch -d "$DEST" -p1 --forward -i "$HERE/patches/fedora/$p"
done
echo "patched tree ready at $DEST"
echo "note: the spec %prep also replaces the greeter background image at build time (mock buildroot only); that step is intentionally not reproduced here."
