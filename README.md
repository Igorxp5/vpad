# v-pad

Userspace Linux daemon that exposes persistent virtual Xbox 360 gamepads
through `uinput`, so games and emulators (Cemu, PCSX2, Steam) always see a
controller in a predictable slot, independent of which physical controller
is connected.

Status: **milestone M0**. The project builds, validates its INI
configuration and ships the SDL3 verification probe skeleton. Virtual pad
creation arrives in M1. Design and roadmap: `docs/ARCHITECTURE.md`,
`.opencode/PLANS.md`, evidence in `docs/RESEARCH.md`.

## Build

Requires GNU `make` and **GCC 16** (the build fails early otherwise).

```sh
make                 # builds build/vpad
make test WERROR=1   # full test suite (CI equivalent)
make probe           # headless SDL3 probe; needs system SDL3 via pkg-config
```

## Usage (M0)

```sh
./build/vpad --check-config                # validate and print config
./build/vpad --check-config --config my.ini
```

Config precedence: `--config` > `$VPAD_CONFIG` >
`$XDG_CONFIG_HOME/vpad/vpad.ini` > `~/.config/vpad/vpad.ini` >
`/etc/vpad/vpad.ini`. With no config file, built-in defaults apply
(`slots = 1`). See `packaging/vpad.ini.example`.

## Layout

- `src/` daemon modules (config, log, util implemented; the rest are
  M1+ skeletons behind stable interfaces)
- `tests/` unit tests, CLI integration tests and the headless
  `tests/tools/vpad-sdl3-probe.c` SDL3 verification tool
- `packaging/` example config (service unit and udev rules arrive with M4)
