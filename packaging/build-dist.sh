#!/bin/sh
# build-dist.sh - build the vpad source tarball.
#
# Usage: sh packaging/build-dist.sh [VERSION]
#   VERSION defaults to the first line of the repo's VERSION file.
#
# Writes build/dist/vpad-<VERSION>.tar.gz (override the directory with
# VPAD_OUT_DIR) and prints the tarball path on the last stdout line so
# other scripts can capture it.
#
# Exit codes: 0 success, 2 invalid version, 3 required tool missing.

set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

die() {
    echo "build-dist: error: $1" >&2
    exit "$2"
}

version=${1:-}
if [ -z "$version" ]; then
    version=$(sed -n '1p' "$ROOT/VERSION" 2>/dev/null || true)
fi
[ -n "$version" ] || die "no version: pass one or create the VERSION file" 2
printf '%s' "$version" | grep -Eq '^[0-9]+(\.[0-9]+)+(-[0-9A-Za-z.]+)?$' ||
    die "invalid version '$version' (expected e.g. 1.2.3 or 1.2.3-rc1)" 2

command -v tar >/dev/null 2>&1 || die "tar is not available" 3

OUT_DIR=${VPAD_OUT_DIR:-$ROOT/build/dist}
tarball="$OUT_DIR/vpad-$version.tar.gz"
mkdir -p "$OUT_DIR"

# Only tracked sources; never ship build artifacts or local state.
members="Makefile VERSION LICENSE README.md AGENTS.md src tests docs packaging kernel"

tmp=$(mktemp "${TMPDIR:-/tmp}/vpad-dist.XXXXXX")
trap 'rm -f "$tmp"' EXIT

tar -C "$ROOT" \
    --owner=0 --group=0 --numeric-owner \
    --transform "s,^,vpad-$version/," \
    -czf "$tmp" $members

mv "$tmp" "$tarball"
trap - EXIT

echo "build-dist: wrote $tarball" >&2
echo "$tarball"
