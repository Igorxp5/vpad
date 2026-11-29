# vpad RPM spec. Normally driven by packaging/build-rpm.sh, which passes
#   --define "vpad_version X.Y.Z" [--define "vpad_dist_version ..."]
#   [--define "vpad_license ..."] [--define "vpad_cc ..."].
#
# The package mirrors `make install PREFIX=/usr`: daemon, example config
# under /etc/vpad, udev rule, systemd user unit and sysusers fragment.
# The unit's ExecStart is rewritten from the /usr/local default to the
# package bindir.

%{!?vpad_version: %global vpad_version 0.0.0-unknown}
%{!?vpad_license: %global vpad_license MIT}
%{!?vpad_cc: %global vpad_cc gcc}
# Debug subpackages are created by the find-debuginfo brp hook, which is
# a Red Hat toolchain (needs eu-strip from elfutils); hosts without it
# fail the %install phase. Default them off so the spec builds on any
# rpm host; opt in with `rpmbuild --with debuginfo`.
%{!?_with_debuginfo: %global debug_package %{nil}}
# Tarball name uses the original release version (may contain '-');
# Version itself is sanitized by build-rpm.sh (no '-' allowed).
%{!?vpad_dist_version: %global vpad_dist_version %{vpad_version}}

Name:           vpad
Version:        %{vpad_version}
Release:        1%{?dist}
Summary:        Virtual Xbox 360 gamepad daemon (uinput)
License:        %{vpad_license}
URL:            https://github.com/igorxp5/vpad
Source0:        vpad-%{vpad_dist_version}.tar.gz

BuildRequires:  gcc
BuildRequires:  make
BuildRequires:  pkg-config
BuildRequires:  systemd-devel

Requires:       systemd
Recommends:     akmod-vpad

%description
vpad creates persistent virtual Xbox 360 pads through uinput and binds
physical controllers to them with per-device mapping profiles, so
emulators (Cemu, PCSX2) and Steam see a stable controller identity.
Force feedback is bridged from the virtual pad to the bound physical
controller. Ships the daemon, udev rules granting the 'vpad' group
access to /dev/uinput, the systemd user service, the sysusers group
definition and a helper that adds installer/human users to the 'vpad'
group on install.

%prep
%setup -q -n vpad-%{vpad_dist_version}

%build
make %{?_smp_mflags} CC=%{vpad_cc} VERSION=%{version}

%install
make install DESTDIR=%{buildroot} PREFIX=%{_prefix} CC=%{vpad_cc} VERSION=%{version} \
    UDEV_RULES_DIR=%{_prefix}/lib/udev/rules.d SYSUSERS_DIR=%{_prefix}/lib/sysusers.d

# /usr/etc is not FHS-clean: the example config belongs in /etc.
# (mv into an existing /etc would nest it, so merge instead.)
if [ -d "%{buildroot}%{_prefix}/etc" ]; then
    mkdir -p "%{buildroot}/etc"
    cp -a "%{buildroot}%{_prefix}/etc/." "%{buildroot}/etc/"
    rm -rf "%{buildroot}%{_prefix}/etc"
fi

# The shipped unit carries the `make install` default PREFIX.
sed -i 's|^ExecStart=/usr/local/bin/vpad$|ExecStart=%{_bindir}/vpad|' \
    "%{buildroot}%{_prefix}/lib/systemd/user/vpad.service"

%post
# Create the 'vpad' group from the shipped sysusers fragment.
if [ -x "%{_bindir}/systemd-sysusers" ]; then
    %{_bindir}/systemd-sysusers %{_prefix}/lib/sysusers.d/vpad.conf || :
fi
# Add the installer's users to the 'vpad' group. RPM scrubs the script
# environment, so the helper falls back to all human users (UID >= 1000)
# when SUDO_USER is not passed through. It never fails the transaction.
if [ -x "%{_prefix}/lib/vpad/vpad-group-setup.sh" ]; then
    %{_prefix}/lib/vpad/vpad-group-setup.sh || :
fi
if [ -x "%{_bindir}/udevadm" ]; then
    %{_bindir}/udevadm control --reload-rules || :
    %{_bindir}/udevadm trigger --subsystem-match=input || :
    # /dev/uinput lives in the misc subsystem, so the input-only trigger
    # above never re-applies the 'vpad' group/0660 rule to its node.
    %{_bindir}/udevadm trigger --sysname-match=uinput || :
fi

%files
%license LICENSE
%{_bindir}/vpad
%dir /etc/vpad
/etc/vpad/vpad.ini.example
%{_prefix}/lib/udev/rules.d/99-vpad.rules
%{_prefix}/lib/udev/rules.d/99-vpad-ctl.rules
%{_prefix}/lib/systemd/user/vpad.service
%{_prefix}/lib/sysusers.d/vpad.conf
%attr(0755,root,root) %{_prefix}/lib/vpad/vpad-group-setup.sh

%changelog
* Fri Nov 20 2026 vpad project - 0.1.0-1
- First packaged release.
