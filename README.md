# vpad

Userspace Linux daemon that exposes persistent virtual Xbox 360 gamepads
through `uinput`, so games and emulators (Cemu, PCSX2, Steam) always see a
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

Prebuilt `.deb` and `.rpm` packages for each release are published on
the [Releases](https://github.com/Igorxp5/vpad/releases) page:

```sh
sudo apt install ./vpad_<version>_amd64.deb     # Debian, Ubuntu, SteamOS
sudo dnf install ./vpad-<version>.x86_64.rpm    # Fedora
```

The packages install the daemon under `/usr`; their install scripts
create the `vpad` group (sysusers) and reload the udev rules
automatically.

### From source

```sh
sudo make install                  # PREFIX=/usr/local by default
sudo systemd-sysusers              # creates the 'vpad' group
sudo udevadm control --reload-rules && sudo udevadm trigger
```

`make install` stages the binary, the example config, the udev rule
(`99-vpad.rules`: `vpad`-group access to `/dev/uinput` plus the pad
classification fallback), the systemd user unit (`vpad.service`) and the
sysusers file. `make uninstall` removes exactly those files; both honor
`DESTDIR` and `PREFIX`.

The daemon user must be in the `vpad` group (uinput access) and the
`input` group (event nodes). Start the daemon per user with:

```sh
systemctl --user enable --now vpad.service
```

## Packaging and releases

```sh
make package   # build .deb and .rpm into build/dist/ (needs dpkg-deb and rpmbuild)
make dist      # build the source tarball into build/dist/
```

The scripts `packaging/build-deb.sh`, `packaging/build-rpm.sh` and
`packaging/build-dist.sh` accept a version argument (default: the
`VERSION` file). The GitHub **Release** workflow is triggered manually
from the Actions tab with a version input (e.g. `1.0.0`): it runs the
full test suite, builds the `.deb`, `.rpm` and source tarball, tags the
repository `v<version>` and publishes a GitHub Release with the
artifacts attached. See `docs/ARCHITECTURE.md` §10.3.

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
