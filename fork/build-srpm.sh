#!/bin/bash
# Assemble the fork SRPM from the pinned, committed artifacts in this
# directory (no network fetches). Run on any Fedora 45 host/VM with
# rpmbuild. Optionally build in mock with BUILD_MOCK=1 (needs mock +
# privileges; this is the isolated-build path used for Stage 1).
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TOP="$HERE/work/rpmbuild"
OUT="$HERE/out"
SPEC="$HERE/sddm-gnome-fork.spec"
# Pinned pristine tarball (Fedora SRPM sddm-0.21.0-16.fc45, Source0).
TARBALL_SHA256="f895de2683627e969e4849dbfbbb2b500787481ca5ba0de6d6dfdae5f1549abf"

command -v rpmbuild >/dev/null || { echo "rpmbuild not found (install 'rpm-build' in a VM/container, never on the daily host drive-by)" >&2; exit 1; }

echo "$TARBALL_SHA256  $HERE/sources/sddm-0.21.0.tar.gz" | sha256sum -c - || {
    echo "pristine tarball checksum mismatch - aborting" >&2; exit 1; }

mkdir -p "$TOP"/{SOURCES,SPECS,BUILD,RPMS,SRPMS} "$OUT"
cp -v "$HERE"/sources/* "$TOP"/SOURCES/
cp -v "$HERE"/patches/fedora/*.patch "$TOP"/SOURCES/
# Fork patches (Stage 3+); glob may be empty on a pristine Stage-1 tree.
for f in "$HERE"/patches/fork/*.patch; do
    [ -e "$f" ] && cp -v "$f" "$TOP"/SOURCES/
done
cp -v "$SPEC" "$TOP"/SPECS/

rpmbuild -bs "$TOP/SPECS/$(basename "$SPEC")" \
    --define "_topdir $TOP" \
    --define "_srcrpmdir $OUT"
ls -lh "$OUT"/*.src.rpm

if [ "${BUILD_MOCK:-0}" = "1" ]; then
    command -v mock >/dev/null || { echo "mock not found" >&2; exit 1; }
    sudo mock -r "${MOCK_CONFIG:-fedora-45-x86_64}" \
        --resultdir "$OUT/mock" --rebuild "$OUT"/*.src.rpm
    ls -lh "$OUT/mock"/*.rpm
fi
