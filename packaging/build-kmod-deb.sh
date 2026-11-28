#!/bin/sh
# build-kmod-deb.sh - build the vpad-dkms Debian package.
#
# Usage: sh packaging/build-kmod-deb.sh [VERSION]
#   VERSION defaults to the first line of the repo's VERSION file.
#
# Packages the optional vpad_ctl kernel sink module as DKMS sources under
# /usr/src/vpad-<VERSION> (docs/ARCHITECTURE.md §10.4). DKMS builds and
# installs the module for the running kernel(s); the package is
# architecture-independent because it ships no compiled .ko. Writes
# build/dist/vpad-dkms_<VERSION>_all.deb (override the directory with
# VPAD_OUT_DIR). Uses dpkg-deb when available and falls back to plain
# tar+ar otherwise.
#
# Exit codes: 0 success, 2 invalid version, 3 required tooling missing.

set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

die() {
    echo "build-kmod-deb: error: $1" >&2
    exit "$2"
}

version=${1:-}
if [ -z "$version" ]; then
    version=$(sed -n '1p' "$ROOT/VERSION" 2>/dev/null || true)
fi
[ -n "$version" ] || die "no version: pass one or create the VERSION file" 2
printf '%s' "$version" | grep -Eq '^[0-9]+(\.[0-9]+)+(-[0-9A-Za-z.]+)?$' ||
    die "invalid version '$version' (expected e.g. 1.2.3 or 1.2.3-rc1)" 2

have_dpkgdeb=0
if command -v dpkg-deb >/dev/null 2>&1; then
    have_dpkgdeb=1
elif ! command -v ar >/dev/null 2>&1 || ! command -v tar >/dev/null 2>&1; then
    die "need dpkg-deb (dpkg-dev), or ar+tar as a fallback, to build a .deb" 3
fi

OUT_DIR=${VPAD_OUT_DIR:-$ROOT/build/dist}
deb="$OUT_DIR/vpad-dkms_${version}_all.deb"
mkdir -p "$OUT_DIR"

work=$(mktemp -d "${TMPDIR:-/tmp}/vpad-dkms.XXXXXX")
trap 'rm -rf "$work"' EXIT

debroot="$work/debroot"
mkdir -p "$debroot/DEBIAN"

echo "build-kmod-deb: building vpad-dkms $version" >&2
# Stage the module source tree (sources + kbuild Makefile + dkms.conf).
sh "$ROOT/packaging/stage-kmod.sh" "$version" \
    "$debroot/usr/src/vpad-$version" >/dev/null

# Debian convention: the package's license text is doc copyright.
if [ -f "$ROOT/LICENSE" ]; then
    mkdir -p "$debroot/usr/share/doc/vpad-dkms"
    install -m644 "$ROOT/LICENSE" "$debroot/usr/share/doc/vpad-dkms/copyright"
fi

maintainer=${VPAD_MAINTAINER:-"vpad project <vpad@igorxp5.example>"}

cat > "$debroot/DEBIAN/control" <<EOF
Package: vpad-dkms
Version: $version
Architecture: all
Section: kernel
Priority: optional
Maintainer: $maintainer
Depends: dkms (>= 2.1), make, gcc
Recommends: linux-headers-generic | linux-headers
Description: virtual Xbox 360 gamepad daemon - kernel sink module (DKMS)
 Provides the optional vpad_ctl kernel module that keeps vpad's virtual
 pads alive across daemon restarts (docs/ARCHITECTURE.md).
 .
 DKMS builds the module from source for the running kernel. The vpad
 daemon does not require it: uinput is the default sink, and the kernel
 sink is enabled with 'sink = kernel' in the vpad configuration. Load
 the module with 'sudo modprobe vpad_ctl' after installation.
EOF

cat > "$debroot/DEBIAN/postinst" <<EOF
#!/bin/sh
set -e
NAME="vpad"
VERSION="$version"
# Register with DKMS and build for the running kernel when its headers are
# present; when they are not, the DKMS kernel-install hook rebuilds later.
if command -v dkms >/dev/null 2>&1; then
    dkms add -m "\$NAME" -v "\$VERSION" || true
    dkms install -m "\$NAME" -v "\$VERSION" || true
fi
echo "vpad-dkms: load the module with 'sudo modprobe vpad_ctl'"
echo "vpad-dkms: enable it with 'sink = kernel' in the vpad configuration."
EOF
chmod 755 "$debroot/DEBIAN/postinst"

cat > "$debroot/DEBIAN/prerm" <<EOF
#!/bin/sh
set -e
NAME="vpad"
VERSION="$version"
if command -v dkms >/dev/null 2>&1; then
    dkms remove -m "\$NAME" -v "\$VERSION" --all || true
fi
EOF
chmod 755 "$debroot/DEBIAN/prerm"

if [ "$have_dpkgdeb" -eq 1 ]; then
    dpkg-deb --root-owner-group --build "$debroot" "$deb"
else
    # Manual assembly: debian-binary + control.tar.gz + data.tar.gz in ar.
    tar -C "$debroot/DEBIAN" --owner=0 --group=0 --numeric-owner \
        -czf "$work/control.tar.gz" .
    tar -C "$debroot" --exclude=./DEBIAN --owner=0 --group=0 \
        --numeric-owner -czf "$work/data.tar.gz" .
    printf '2.0\n' > "$work/debian-binary"
    rm -f "$deb"
    ( cd "$work" && ar rc "$deb" debian-binary control.tar.gz data.tar.gz )
fi

echo "build-kmod-deb: wrote $deb" >&2
echo "$deb"
