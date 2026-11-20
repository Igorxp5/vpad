# v-pad

Userspace Linux daemon that exposes persistent virtual Xbox 360 gamepads
through `uinput`, so games and emulators (Cemu, PCSX2, Steam) always see a
controller in a predictable slot, independent of which physical controller
is connected.

Status: **milestone M1**. The daemon creates persistent virtual Xbox 360
pads through `uinput` (slot-ordered, neutral startup baseline, clean
SIGINT/SIGTERM shutdown) and validates its INI configuration. Physical
controller input arrives in M2. Design and roadmap:
`docs/ARCHITECTURE.md`, `.opencode/PLANS.md`, evidence in
`docs/RESEARCH.md`.

## Build

Requires GNU `make` and **GCC 16** (the build fails early otherwise).

```sh
make                 # builds build/vpad
make test WERROR=1   # full test suite (CI equivalent)
make probe           # headless SDL3 probe; needs system SDL3 via pkg-config
```

## Usage

```sh
./build/vpad                           # run the daemon (slots from config)
./build/vpad --once                    # create pads, emit neutral, exit 0
./build/vpad --check-config            # validate and print config
./build/vpad --check-config --config my.ini
```

The daemon creates `v-pad Slot N` pads (`045e:028e`, version `0x0114 +
slot`) with the full Xbox 360 capability set and exits cleanly on
SIGINT/SIGTERM. Creating devices needs access to `/dev/uinput` (see
`docs/ARCHITECTURE.md` §10; group/udev rules ship fully with M4, a
fallback classification rule is at `packaging/99-vpad.rules`).

Config precedence: `--config` > `$VPAD_CONFIG` >
`$XDG_CONFIG_HOME/vpad/vpad.ini` > `~/.config/vpad/vpad.ini` >
`/etc/vpad/vpad.ini`. With no config file, built-in defaults apply
(`slots = 1`). See `packaging/vpad.ini.example`.

## Layout

- `src/` daemon modules (config, log, util, sink/sink_uinput, slot
  implemented; source, mapping, policy, ff are M2+ skeletons behind
  stable interfaces)
- `tests/` unit tests, CLI integration tests and the headless
  `tests/tools/vpad-sdl3-probe.c` SDL3 verification tool
- `packaging/` example config and the `99-vpad.rules` udev fallback rule
  (service unit and group-access rules arrive with M4)
