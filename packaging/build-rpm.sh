#!/bin/sh
# build-rpm.sh - build an RPM package for vpad.
#
# Usage: sh packaging/build-rpm.sh [VERSION]
#   VERSION defaults to the first line of the repo's VERSION file.
#
# Builds the source tarball via build-dist.sh and runs rpmbuild against
# packaging/vpad.spec, copying the results into build/dist/ (override
# the directory with VPAD_OUT_DIR). The package installs under /usr with the
# same layout fixes as the .deb (unit ExecStart -> /usr/bin/vpad,
# example config under /etc).
#
# Exit codes: 0 success, 2 invalid version, 3 required tooling missing.

set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

die() {
    echo "build-rpm: error: $1" >&2
    exit "$2"
}

version=${1:-}
if [ -z "$version" ]; then
    version=$(sed -n '1p' "$ROOT/VERSION" 2>/dev/null || true)
fi
[ -n "$version" ] || die "no version: pass one or create the VERSION file" 2
printf '%s' "$version" | grep -Eq '^[0-9]+(\.[0-9]+)+(-[0-9A-Za-z.]+)?$' ||
    die "invalid version '$version' (expected e.g. 1.2.3 or 1.2.3-rc1)" 2

command -v rpmbuild >/dev/null 2>&1 ||
    die "rpmbuild is not available (install rpm-build)" 3

OUT_DIR=${VPAD_OUT_DIR:-$ROOT/build/dist}
mkdir -p "$OUT_DIR"

tarball=$(sh "$ROOT/packaging/build-dist.sh" "$version" | tail -n 1)
[ -f "$tarball" ] || die "build-dist.sh did not produce a tarball" 3

# RPM Version may not contain '-': map the Debian-style suffix separator
# to '~' (which also sorts correctly) while keeping the tarball name.
rpm_version=$(printf '%s' "$version" | tr '-' '~')

work=$(mktemp -d "${TMPDIR:-/tmp}/vpad-rpm.XXXXXX")
trap 'rm -rf "$work"' EXIT

mkdir -p "$work/rpmbuild/SOURCES"
cp "$tarball" "$work/rpmbuild/SOURCES/"

echo "build-rpm: rpmbuild vpad-$rpm_version" >&2
rpmbuild -bb "$ROOT/packaging/vpad.spec" \
    ${VPAD_RPM_NODEPS:+--nodeps} \
    --define "_topdir $work/rpmbuild" \
    --define "_sourcedir $work/rpmbuild/SOURCES" \
    --define "vpad_version $rpm_version" \
    --define "vpad_dist_version $version" \
    ${VPAD_RPM_LICENSE:+--define "vpad_license $VPAD_RPM_LICENSE"} \
    ${CC:+--define "vpad_cc $CC"} >&2

found=0
for rpm in "$work"/rpmbuild/RPMS/*/*.rpm; do
    [ -f "$rpm" ] || continue
    mv "$rpm" "$OUT_DIR/"
    echo "build-rpm: wrote $OUT_DIR/$(basename "$rpm")" >&2
    echo "$OUT_DIR/$(basename "$rpm")"
    found=1
done
[ "$found" -eq 1 ] || die "rpmbuild produced no RPMs" 1

# Optional kernel sink module package (akmod-vpad / kmod-vpad), built from
# packaging/vpad-kmod.spec via kmodtool (docs/ARCHITECTURE.md §10.4). The
# version is substituted into a staged spec copy so the source RPM akmods
# later rebuilds carries the same version. Best effort: without kmodtool
# the userspace packages above are still produced.
if command -v kmodtool >/dev/null 2>&1; then
    mkdir -p "$work/rpmbuild/SPECS"
    sed "s|@VPAD_VERSION@|$rpm_version|g; s|@VPAD_DIST_VERSION@|$version|g" \
        "$ROOT/packaging/vpad-kmod.spec" > "$work/rpmbuild/SPECS/vpad-kmod.spec"
    echo "build-rpm: rpmbuild vpad-kmod-$rpm_version" >&2
    rpmbuild -bb "$work/rpmbuild/SPECS/vpad-kmod.spec" \
        ${VPAD_RPM_NODEPS:+--nodeps} \
        --define "_topdir $work/rpmbuild" \
        --define "_sourcedir $work/rpmbuild/SOURCES" >&2
    found_kmod=0
    for rpm in "$work"/rpmbuild/RPMS/*/*.rpm; do
        [ -f "$rpm" ] || continue
        mv "$rpm" "$OUT_DIR/"
        echo "build-rpm: wrote $OUT_DIR/$(basename "$rpm")" >&2
        found_kmod=1
    done
    [ "$found_kmod" -eq 1 ] || die "rpmbuild produced no kernel module RPMs" 1
else
    echo "build-rpm: warning: kmodtool not found; skipping the kernel module" \
        "package (akmod-vpad/kmod-vpad)" >&2
fi
