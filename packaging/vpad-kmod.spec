# vpad-kmod RPM spec: builds the akmod-vpad / kmod-vpad packages that
# carry the optional vpad_ctl kernel sink module (docs/ARCHITECTURE.md
# §10.4). Normally driven by packaging/build-rpm.sh, which substitutes the
# @VPAD_VERSION@ / @VPAD_DIST_VERSION@ placeholders below into a staged
# copy of this spec.
#
# Layout follows the RPMFusion akmods convention: the akmod-vpad package
# ships the module sources and lets akmods rebuild them for the running
# kernel; kmod-vpad is the metapackage that tracks it. The module is
# optional: the vpad daemon works without it (uinput is the default sink).

%if 0%{?fedora} || 0%{?rhel}
%global buildforkernels akmod
%endif
%global debug_package %{nil}

# Version placeholders: build-rpm.sh substitutes @VPAD_VERSION@ (RPM-safe,
# no '-') and @VPAD_DIST_VERSION@ (the original release string) into a
# staged copy, so the source RPM that akmods later rebuilds carries the
# same version. Building this file directly without substitution fails
# loudly (illegal character in Version).
%{!?vpad_version: %global vpad_version @VPAD_VERSION@}
%{!?vpad_dist_version: %global vpad_dist_version @VPAD_DIST_VERSION@}

Name:           vpad-kmod
Version:        %{vpad_version}
Release:        1%{?dist}
Summary:        Virtual Xbox 360 gamepad daemon - persistence kernel module
License:        GPLv2+
URL:            https://github.com/igorxp5/vpad
Source0:        vpad-%{vpad_dist_version}.tar.gz

# kmodtool emits the kmod-vpad / akmod-vpad package sections here, using
# "vpad" as the kmod name so the packages are named kmod-vpad / akmod-vpad.
%{expand:%(kmodtool --target %{_target_cpu} --kmodname vpad %{?buildforkernels:--%{buildforkernels}} %{?kernels:--for-kernels "%{?kernels}"} 2>/dev/null)}

%description
The optional vpad_ctl kernel module keeps vpad's virtual pads alive
across daemon restarts. The vpad daemon does not require it: uinput is
the default sink, and the kernel sink is enabled with `sink = kernel`.
akmods builds the module for each installed kernel.

# kmodtool's generated packages require the "<kmod>-common" virtual
# provide; supply it here so the akmod/kmod packages are self-contained
# (RPMFusion relies on the driver package for this).
%package -n %{pkg_kmod_name}-common
Summary:        Common files for the vpad kernel sink module
License:        GPLv2+
%description -n %{pkg_kmod_name}-common
Shared files for the vpad akmod and kmod packages. The vpad daemon does
not require the kernel module.
%files -n %{pkg_kmod_name}-common
%license LICENSE
%doc README.md

%prep
# Error out early if kmodtool could not generate the template.
%{?kmodtool_check}
%setup -q -n vpad-%{vpad_dist_version}

%build
# Empty in akmod mode (kmodtool prints no kernel_versions); akmods later
# rebuilds with --define "kernels <kv>___<kernelsrc>" and this loop then
# compiles the module for that kernel.
for kernel_version in %{?kernel_versions}; do
    kdir="${kernel_version##*___}"
    builddir="_kmod_build_${kernel_version%%___*}"
    sh packaging/stage-kmod.sh %{vpad_dist_version} "$builddir"
    make -C "$kdir" M="$PWD/$builddir" modules
done

%install
for kernel_version in %{?kernel_versions}; do
    builddir="_kmod_build_${kernel_version%%___*}"
    mkdir -p "%{buildroot}%{kmodinstdir_prefix}/${kernel_version%%___*}/%{kmodinstdir_postfix}"
    install -D -m 0755 "$builddir/vpad_ctl.ko" \
        "%{buildroot}%{kmodinstdir_prefix}/${kernel_version%%___*}/%{kmodinstdir_postfix}/vpad_ctl.ko"
done
# In akmod mode this builds the source RPM that akmods stores and rebuilds.
%{?akmod_install}

%changelog
* Sat Nov 28 2026 vpad project - 0.1.0-1
- Initial kernel module package.
