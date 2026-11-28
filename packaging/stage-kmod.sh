#!/bin/sh
# stage-kmod.sh - stage the self-contained vpad_ctl module source tree.
#
# Usage: sh packaging/stage-kmod.sh <version> <outdir>
#
# Writes the optional kernel sink module's sources together with a kbuild
# Makefile and a dkms.conf into <outdir>, so the DKMS (.deb) and akmods
# (.rpm) packages can build the module against the target kernel's headers
# without the top-level Makefile. The release version is baked into the
# kbuild fragment as -DVPAD_MODULE_VERSION.
#
# Exit codes: 0 success, 2 invalid version/usage, 3 module source missing.

set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

die() {
    echo "stage-kmod: error: $1" >&2
    exit "$2"
}

version=${1:-}
outdir=${2:-}
[ -n "$version" ] && [ -n "$outdir" ] ||
    die "usage: stage-kmod.sh <version> <outdir>" 2
printf '%s' "$version" | grep -Eq '^[0-9]+(\.[0-9]+)+(-[0-9A-Za-z.]+)?$' ||
    die "invalid version '$version' (expected e.g. 1.2.3 or 1.2.3-rc1)" 2

src="$ROOT/src/kernel"
[ -r "$src/vpad_ctl.c" ] || die "module source not found at $src/vpad_ctl.c" 3
[ -r "$src/vpad_ctl_uapi.h" ] || die "uAPI header not found at $src/vpad_ctl_uapi.h" 3

mkdir -p "$outdir"
cp "$src/vpad_ctl.c" "$src/vpad_ctl_uapi.h" "$outdir/"

# kbuild fragment with the release version baked in. kbuild with `M=<dir>`
# reads a Makefile/Kbuild in that directory, so this is all the module
# build needs.
{
    printf '%s\n' 'obj-m += vpad_ctl.o'
    printf 'ccflags-y += -DVPAD_MODULE_VERSION=\\"%s\\"\n' "$version"
} > "$outdir/Makefile"

# dkms.conf: used by the vpad-dkms .deb. ${kernel_source_dir}, ${dkms_tree},
# ${kernelver} and ${PACKAGE_*} are DKMS-provided shell variables, so they
# are written literally (the \ escapes keep the build shell from expanding
# them here). Harmless in the akmods tree.
cat > "$outdir/dkms.conf" <<EOF
PACKAGE_NAME="vpad"
PACKAGE_VERSION="$version"
BUILT_MODULE_NAME[0]="vpad_ctl"
DEST_MODULE_LOCATION[0]="/updates"
AUTOINSTALL="yes"
MAKE[0]="make -C \${kernel_source_dir} M=\${dkms_tree}/\${PACKAGE_NAME}/\${PACKAGE_VERSION}/build modules"
CLEAN="make -C \${kernel_source_dir} M=\${dkms_tree}/\${PACKAGE_NAME}/\${PACKAGE_VERSION}/build clean"
EOF

echo "$outdir"
