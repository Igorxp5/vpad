# vpad

Userspace Linux daemon that exposes virtual Xbox 360 gamepads through
`uinput` (or an optional kernel sink for persistence across daemon
restarts), so games and emulators (Cemu, PCSX2, Steam) always see a
controller in a predictable slot, independent of which physical controller
is connected.

Status: the daemon creates persistent virtual Xbox 360
pads through `uinput` (slot-ordered, neutral startup baseline, clean
SIGINT/SIGTERM shutdown), binds physical controllers to slots with
hotplug and per-device mapping profiles, bridges force feedback (rumble)
from applications on the virtual pads to the bound physical controllers,
and installs as a systemd **user** service with udev/sysusers packaging.
Design and roadmap: `docs/ARCHITECTURE.md`, `docs/PLAN.md`,
evidence in `docs/RESEARCH.md`.

## Build

Requires GNU `make` and **GCC 12 or newer** (the build fails early
otherwise).

```sh
make                 # builds build/bin/vpad
make test WERROR=1   # full test suite (CI equivalent)
make probe           # headless SDL3 probe; needs system SDL3 via pkg-config
```

## Install

### From a GitHub Release

Prebuilt `.deb`, `.rpm` and Arch (`.pkg.tar.zst`) packages for each
release are published on the
[Releases](https://github.com/Igorxp5/vpad/releases) page:

```sh
sudo apt install ./vpad_<version>_amd64.deb     # Debian, Ubuntu, SteamOS
sudo dnf install ./vpad-<version>.x86_64.rpm    # Fedora
sudo pacman -U ./vpad-<version>-1-x86_64.pkg.tar.zst   # Arch Linux
```

The packages install the daemon under `/usr`; their install scripts
create the `vpad` group (sysusers), add you to it (the `sudo` invoker,
or — when that is unknown — every human user), and reload the udev
rules automatically (on Arch, the systemd and udev package hooks apply
the group, and the shipped pacman hook adds the users).

Group membership only activates at the next login, so after installing
**log out and back in**, then enable the service once per user:

```sh
systemctl --user enable --now vpad.service
```

The optional kernel sink (persistent pads across daemon restarts) ships
as a **separate** source-based package, so it can build against your
kernel: `vpad-dkms` (Debian/Ubuntu and Arch, via DKMS) or `akmod-vpad`
(Fedora/RHEL, via akmods). The daemon works without it. Install it only
if you want `sink = kernel`:

```sh
sudo apt install ./vpad-dkms_<version>_all.deb   # Debian, Ubuntu, SteamOS
sudo dnf install ./akmod-vpad-<version>.*.rpm    # Fedora
sudo pacman -U ./vpad-dkms-<version>-1-any.pkg.tar.zst  # Arch Linux
sudo modprobe vpad_ctl
```

### From source

```sh
sudo make install    # does the full system setup, group membership included
```

One `sudo make install` stages the binary, the example config, the udev
rule (`99-vpad.rules`: `vpad`-group access to `/dev/uinput` plus the
pad classification fallback), the systemd user unit (`vpad.service`),
the sysusers file and the group-setup helper
(`/usr/local/lib/vpad/vpad-group-setup.sh`); it then creates the `vpad`
group (`systemd-sysusers`), adds your user to it (the `sudo` invoker,
or — when that is unknown — every human user), reloads the udev rules
and re-applies them to
the existing devices — including the `/dev/uinput` node itself, which
lives in the `misc` subsystem, so a plain input-subsystem trigger
would miss it. `make uninstall` removes exactly those files and
reloads udev again; both honor `DESTDIR` and `PREFIX`. Staged installs
(`DESTDIR=...`, used by the packaging scripts) skip the sysusers/udev
and group steps so they never touch the build host.

If `/dev/uinput` still shows `crw------- root root` after installing
an older version (its rule was reloaded but never re-applied to the
existing node), re-apply it with:

```sh
sudo udevadm control --reload-rules && sudo udevadm trigger --sysname-match=uinput
```

**Why installation needs sudo:** it writes into system directories,
installs a udev rule and a sysusers group definition, creates the
`vpad` group, adds users to it and reloads the udev daemon — all
privileged system configuration. The daemon itself never needs root: it
runs as a systemd **user** service and gets device access through group
membership (`vpad` for uinput and the optional kernel sink's
`/dev/vpad-ctl`, `input` for event nodes).

Install adds you to `vpad` automatically; membership only activates at
the **next login**, and no installer can change the credentials of a
session that is already running. A daemon running as a systemd user
service inside your login session normally reads physical pads through
the seat's device ACLs, so plain `vpad` membership is enough; add the
`input` group only if you run the daemon or the test suite outside a
login session:

```sh
sudo usermod -aG input $USER   # optional; then log out and back in
```

To use the new `vpad` membership in the **current session without
logging out** (for example for a source build's test suite), run the
commands that need it through the group:

```sh
sg vpad -c 'make test WERROR=1'   # one command with the vpad group active
newgrp vpad                       # or an interactive shell with it
```

The systemd **user** service is the exception: the user manager keeps
the group list from login time and `systemctl --user daemon-reexec`
does not refresh it, so `vpad.service` needs a fresh login. Start
the daemon per user with:

```sh
systemctl --user enable --now vpad.service
```

## Packaging and releases

```sh
make package   # .deb, .rpm, Arch and kernel-module packages into build/dist/
               # (needs dpkg-deb, rpmbuild and/or makepkg; kmodtool for the
               # module; makepkg must not run as root)
make dist      # build the source tarball into build/dist/
```

The scripts `packaging/build-deb.sh`, `packaging/build-kmod-deb.sh`,
`packaging/build-rpm.sh`, `packaging/build-arch.sh`,
`packaging/stage-kmod.sh` and `packaging/build-dist.sh` accept a version
argument (default: the `VERSION` file). The GitHub **Release** workflow
is triggered manually from the Actions tab with a version input (e.g.
`1.0.0`): it runs the full test suite, builds the `.deb`, `.rpm`, Arch
and kernel-module packages plus the source tarball, tags the repository
`v<version>` and publishes a GitHub Release with the artifacts attached.
The Arch PKGBUILDs under `packaging/arch/` are also AUR-ready. See
`docs/ARCHITECTURE.md` §10.3 and §10.4.

## Running the full test suite

The suite is deterministic and runs headless, but some tests are gated
on tools and device access; when a gate is missing they report `SKIP`
(exit `77`) instead of failing. To exercise everything, install the
optional dependencies:

```sh
sudo dnf install libudev-devel SDL3-devel rpm-build kmodtool dpkg   # Fedora
sudo apt install libudev-dev libsdl3-dev rpm dpkg                   # Debian/Ubuntu
```

- `libudev-devel`: compiles the udev hotplug backend (without it the
  inotify fallback is built and the udev path is not tested);
- `SDL3-devel`: builds the headless `vpad-sdl3-probe` used by the SDL3
  verification tests;
- `rpm-build` / `dpkg`: run the `.rpm` / `.deb` packaging build tests;
- `kmodtool` (with `rpm-build`): build and test the `akmod-vpad` /
  `kmod-vpad` kernel-module packages.

The 16 tests that drive real virtual gamepads through `/dev/uinput`
need the same group access a normal install sets up (see Install — it
is not test-specific). If vpad is already installed system-wide, the
group, the membership and the rules exist; just log out and back in
once after installing. To prepare a machine *without*
installing the daemon:

```sh
sudo install -Dm644 packaging/vpad.sysusers /usr/lib/sysusers.d/vpad.conf
sudo install -Dm644 packaging/99-vpad.rules /etc/udev/rules.d/99-vpad.rules
sudo systemd-sysusers
sudo udevadm control --reload-rules && sudo udevadm trigger
sudo usermod -aG vpad $USER   # then log out and back in
```

Both steps above need privilege only to change system state; to pick
up the *group* membership without logging out, prefix the test run
with `sg` instead: `sg vpad -c 'make test WERROR=1'`.

Then run:

```sh
make test WERROR=1
```

With every dependency present the summary reports `skipped=0`. If
tests still skip, `./build/bin/vpad doctor` pinpoints the missing
permission.

## Usage

```sh
./build/bin/vpad                           # run the daemon (slots from config)
./build/bin/vpad --once                    # create pads, emit neutral, exit 0
./build/bin/vpad --check-config            # validate and print config
./build/bin/vpad discover                  # probe devices + chosen profiles
./build/bin/vpad list                      # slots, live pads, live bindings
./build/bin/vpad doctor                    # environment health check
```

`vpad doctor` checks uinput access, event-node permissions, Steam Input
virtual pads (`28de:11ff`, which would duplicate events) and config
sanity; it exits 0 when nothing is wrong and 1 when problems were found.

The daemon creates `vpad Slot N` pads (`045e:028e`, version `0x0114 +
slot`) with the full Xbox 360 capability set and exits cleanly on
SIGINT/SIGTERM. Force feedback uploaded by games on the virtual pads is
answered immediately and translated to the bound controller, degrading
to rumble when the controller cannot represent an effect.

Config precedence: `--config` > `$VPAD_CONFIG` >
`$XDG_CONFIG_HOME/vpad/vpad.ini` > `~/.config/vpad/vpad.ini` >
`/etc/vpad/vpad.ini`. With no config file, built-in defaults apply
(`slots = 1`). See `packaging/vpad.ini.example`.

For the full user guide — permissions, configuration, binding policies,
the `attach`/`map` profile CLI and the optional persistent kernel sink —
see **[docs/USAGE.md](docs/USAGE.md)**.
