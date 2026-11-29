#!/bin/sh
# build-deb.sh - build a Debian .deb package for vpad.
#
# Usage: sh packaging/build-deb.sh [VERSION]
#   VERSION defaults to the first line of the repo's VERSION file.
#
# Stages a distro-style install (PREFIX=/usr) through `make install` and
# assembles build/dist/vpad_<VERSION>_<arch>.deb (override the directory
# with VPAD_OUT_DIR). Uses dpkg-deb when available and falls back to plain
# tar+ar otherwise. Packages always install under /usr: the shipped
# systemd user unit's ExecStart is rewritten to /usr/bin/vpad and the
# example config is moved from $(PREFIX)/etc to /etc.
#
# Exit codes: 0 success, 2 invalid version, 3 required tooling missing.

set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

die() {
    echo "build-deb: error: $1" >&2
    exit "$2"
}

version=${1:-}
if [ -z "$version" ]; then
    version=$(sed -n '1p' "$ROOT/VERSION" 2>/dev/null || true)
fi
[ -n "$version" ] || die "no version: pass one or create the VERSION file" 2
printf '%s' "$version" | grep -Eq '^[0-9]+(\.[0-9]+)+(-[0-9A-Za-z.]+)?$' ||
    die "invalid version '$version' (expected e.g. 1.2.3 or 1.2.3-rc1)" 2

command -v make >/dev/null 2>&1 || die "make is not available" 3

have_dpkgdeb=0
if command -v dpkg-deb >/dev/null 2>&1; then
    have_dpkgdeb=1
elif ! command -v ar >/dev/null 2>&1 || ! command -v tar >/dev/null 2>&1; then
    die "need dpkg-deb (dpkg-dev), or ar+tar as a fallback, to build a .deb" 3
fi

# Debian architecture name.
if [ "$have_dpkgdeb" -eq 1 ] && arch=$(dpkg --print-architecture 2>/dev/null); then
    :
else
    case $(uname -m) in
        x86_64) arch=amd64 ;;
        aarch64) arch=arm64 ;;
        i*86) arch=i386 ;;
        armv*) arch=armhf ;;
        *) arch=$(uname -m) ;;
    esac
fi

OUT_DIR=${VPAD_OUT_DIR:-$ROOT/build/dist}
deb="$OUT_DIR/vpad_${version}_${arch}.deb"
mkdir -p "$OUT_DIR"

# Dedicated build directory so package builds never clobber the
# developer's build/ tree (different -DVPAD_VERSION).
PKG_BUILD=${VPAD_PKG_BUILD_DIR:-build/pkg-deb}
ccargs=""
[ -n "${CC:-}" ] && ccargs="CC=$CC"

echo "build-deb: building vpad $version (arch $arch)" >&2
# shellcheck disable=SC2086
make -C "$ROOT" BUILD="$PKG_BUILD" VERSION="$version" $ccargs all

work=$(mktemp -d "${TMPDIR:-/tmp}/vpad-deb.XXXXXX")
trap 'rm -rf "$work"' EXIT

stage="$work/stage"
# shellcheck disable=SC2086
make -C "$ROOT" BUILD="$PKG_BUILD" VERSION="$version" $ccargs \
    install DESTDIR="$stage" PREFIX=/usr \
    UDEV_RULES_DIR=/usr/lib/udev/rules.d SYSUSERS_DIR=/usr/lib/sysusers.d

# Distro layout fixes: /usr/etc is not FHS-clean and the shipped unit
# points at the `make install` default PREFIX.
if [ -d "$stage/usr/etc" ]; then
    mkdir -p "$stage/etc"
    cp -a "$stage/usr/etc/." "$stage/etc/"
    rm -rf "$stage/usr/etc"
fi
sed -i 's|^ExecStart=/usr/local/bin/vpad$|ExecStart=/usr/bin/vpad|' \
    "$stage/usr/lib/systemd/user/vpad.service"

debroot="$work/debroot"
mkdir -p "$debroot/DEBIAN"
mv "$stage/usr" "$stage/etc" "$debroot/"

# Debian convention: the package's license text is doc copyright.
if [ -f "$ROOT/LICENSE" ]; then
    mkdir -p "$debroot/usr/share/doc/vpad"
    install -m644 "$ROOT/LICENSE" "$debroot/usr/share/doc/vpad/copyright"
fi

maintainer=${VPAD_MAINTAINER:-"vpad project <vpad@igorxp5.example>"}

cat > "$debroot/DEBIAN/control" <<EOF
Package: vpad
Version: $version
Architecture: $arch
Section: utils
Priority: optional
Maintainer: $maintainer
Depends: systemd, udev
Recommends: vpad-dkms
Description: virtual Xbox 360 gamepad daemon
 vpad creates persistent virtual Xbox 360 pads through uinput and binds
 physical controllers to them, so emulators (Cemu, PCSX2) and Steam see
 a stable controller identity. Ships the daemon, the udev rules granting
 the 'vpad' group access to /dev/uinput, the systemd user service, the
 sysusers group definition and a helper that adds installer/human users
 to the 'vpad' group on install.
EOF

cat > "$debroot/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
# Create the 'vpad' group from the shipped sysusers fragment.
if command -v systemd-sysusers >/dev/null 2>&1; then
    systemd-sysusers /usr/lib/sysusers.d/vpad.conf || true
fi
# Add the sudo invoker (or, if unknown, every human user) to the 'vpad'
# group. The helper never fails the install and prints the remaining
# manual hints (re-login, optional 'input' group, service enable).
if [ -x /usr/lib/vpad/vpad-group-setup.sh ]; then
    /usr/lib/vpad/vpad-group-setup.sh || true
else
    echo "vpad: add daemon users to the 'vpad' group with"
    echo "vpad: 'usermod -aG vpad <user>', then re-login."
fi
if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules || true
    udevadm trigger --subsystem-match=input || true
    # /dev/uinput lives in the misc subsystem, so the input-only trigger
    # above never re-applies the 'vpad' group/0660 rule to its node.
    udevadm trigger --sysname-match=uinput || true
fi
echo "vpad: enable the service with 'systemctl --user enable --now vpad.service'."
EOF
chmod 755 "$debroot/DEBIAN/postinst"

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

echo "build-deb: wrote $deb" >&2
echo "$deb"
