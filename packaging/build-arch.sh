#!/bin/sh
# build-arch.sh - build Arch Linux packages for vpad.
#
# Usage: sh packaging/build-arch.sh [VERSION]
#   VERSION defaults to the first line of the repo's VERSION file.
#
# Builds the source tarball via build-dist.sh, stages the PKGBUILDs from
# packaging/arch/*/PKGBUILD.in (substituting the version and the tarball
# checksum) and runs makepkg, copying the resulting .pkg.tar.zst files into
# build/dist/ (override the directory with VPAD_OUT_DIR). The packages install
# under /usr with the same layout fixes as the .deb/.rpm (unit ExecStart ->
# /usr/bin/vpad, example config under /etc). makepkg refuses to run as root,
# so run this as a normal user (the release workflow does the same).
#
# Exit codes: 0 success, 2 invalid version, 3 required tooling missing.

set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

die() {
    echo "build-arch: error: $1" >&2
    exit "$2"
}

version=${1:-}
if [ -z "$version" ]; then
    version=$(sed -n '1p' "$ROOT/VERSION" 2>/dev/null || true)
fi
[ -n "$version" ] || die "no version: pass one or create the VERSION file" 2
printf '%s' "$version" | grep -Eq '^[0-9]+(\.[0-9]+)+(-[0-9A-Za-z.]+)?$' ||
    die "invalid version '$version' (expected e.g. 1.2.3 or 1.2.3-rc1)" 2

command -v makepkg >/dev/null 2>&1 ||
    die "makepkg is not available (install base-devel)" 3
command -v sha256sum >/dev/null 2>&1 ||
    die "sha256sum is not available (install coreutils)" 3

[ "$(id -u)" -ne 0 ] ||
    die "makepkg must not run as root; run as a normal user" 3

# Arch pkgver may not contain '-' (that is the pkgrel separator), so the
# release suffix is stripped for the package version while the tarball keeps
# the original name (same idea as the RPM '-' -> '~' mapping).
pkgver=$(printf '%s' "$version" | tr -d '-')

OUT_DIR=${VPAD_OUT_DIR:-$ROOT/build/dist}
mkdir -p "$OUT_DIR"

work=$(mktemp -d "${TMPDIR:-/tmp}/vpad-arch.XXXXXX")
trap 'rm -rf "$work"' EXIT

# Release tarball. build-dist.sh validates the original version string and
# names the top directory after it, so for a suffixed version the tree is
# repacked under the sanitized name that makepkg expects ($srcdir/vpad-$pkgver).
orig=$(VPAD_OUT_DIR="$work" sh "$ROOT/packaging/build-dist.sh" "$version" | \
    tail -n 1)
[ -f "$orig" ] || die "build-dist.sh did not produce a tarball" 3
tarball="$work/vpad-$pkgver.tar.gz"
if [ "$version" != "$pkgver" ]; then
    # Repack so both the archive name and its top directory use the
    # sanitized version that makepkg extracts into ($srcdir/vpad-$pkgver).
    tar -xzf "$orig" -C "$work"
    mv "$work/vpad-$version" "$work/vpad-$pkgver"
    ( cd "$work" && tar -czf "vpad-$pkgver.tar.gz" "vpad-$pkgver" )
elif [ "$orig" != "$tarball" ]; then
    cp "$orig" "$tarball"
fi
sum=$(sha256sum "$tarball" | cut -d' ' -f1)

makepkg_flags="-f --noconfirm"
if [ -n "${VPAD_ARCH_NODEPS:-}" ]; then
    makepkg_flags="$makepkg_flags --nodeps"
fi

for pkg in vpad vpad-dkms; do
    stage="$work/build-$pkg"
    mkdir -p "$stage"
    cp "$tarball" "$stage/"
    sed -e "s|@VPAD_VERSION@|$pkgver|g" \
        -e "s|@VPAD_DIST_VERSION@|$version|g" \
        -e "s|@VPAD_SHA256@|$sum|g" \
        "$ROOT/packaging/arch/$pkg/PKGBUILD.in" > "$stage/PKGBUILD"
    if [ -f "$ROOT/packaging/arch/$pkg/$pkg.install.in" ]; then
        sed -e "s|@VPAD_DIST_VERSION@|$version|g" \
            "$ROOT/packaging/arch/$pkg/$pkg.install.in" \
            > "$stage/$pkg.install"
    fi

    echo "build-arch: makepkg $pkg-$pkgver" >&2
    # shellcheck disable=SC2086
    ( cd "$stage" && makepkg $makepkg_flags ) >&2

    found=0
    for built in "$stage"/*.pkg.tar.zst; do
        [ -f "$built" ] || continue
        mv "$built" "$OUT_DIR/"
        echo "build-arch: wrote $OUT_DIR/$(basename "$built")" >&2
        echo "$OUT_DIR/$(basename "$built")"
        found=1
    done
    [ "$found" -eq 1 ] || die "makepkg produced no package for $pkg" 1
done
