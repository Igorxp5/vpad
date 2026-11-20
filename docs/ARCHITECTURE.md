# v-pad Architecture

## 1. Summary

v-pad is a userspace C daemon that exposes persistent virtual Xbox 360 gamepads
through Linux `uinput`. Physical controllers are read through evdev, normalized
and mapped, then forwarded to a virtual pad in a stable slot. Virtual pads exist
even when no physical controller is connected and report a neutral state until a
controller is bound.

Core decisions:

- **Userspace daemon**, not a kernel module.
- **uinput** output, one virtual pad per configured slot.
- Default **one** slot; `slots` may be increased (for example to four).
- All virtual pads expose the **Xbox 360** layout.
- Binding policy is modular; the first implementation is first-come-first-served.
- Configuration is INI, overridable via `VPAD_CONFIG`.
- Build with **GCC 16** and `make`.
- C17, no C++.

See `docs/RESEARCH.md` for the evidence behind these decisions.

## 2. Build and toolchain

### 2.1 Required toolchain

- **GCC 16** (`gcc-16`) or a compiler explicitly reporting major version 16.
- GNU `make`.
- Linux kernel headers (`linux/input.h`, `linux/uinput.h`).
- Optional: `libudev` development headers for hotplug/enumeration.
- Optional for the test suite: `pkg-config` and **SDL3 development headers**
  (`SDL3-devel`). The SDL tests use the system SDL3 library; SDL is **not**
  vendored as a git submodule.

The Makefile defaults to `CC ?= gcc-16` and falls back to plain `gcc` when
`gcc-16` is not installed. It must fail early if the compiler is not GCC
major version 16. Since M0 the guard verifies `__GNUC__ == 16` (and rejects
anything defining `__clang__`) via `$(CC) -E -dM`, so a compiler reporting a
different major version, or not being GCC at all, stops the build with a
clear message. `make clean` works even without a valid toolchain.

### 2.2 Mandatory flags

Recommended baseline:

```make
CC      ?= gcc-16
CSTD    ?= -std=c17
WARN    ?= -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wstrict-prototypes
CPPFLAGS+= -D_GNU_SOURCE
CFLAGS  += $(CSTD) $(WARN) -O2 -g
LDFLAGS +=
LDLIBS  +=
```

Development/test builds may add sanitizers:

```make
make SANITIZE=1 test
```

`-Werror` is required in CI (`make WERROR=1 test`) but optional for local
experimentation.

### 2.3 Make targets

At minimum:

| Target | Purpose |
| --- | --- |
| `all` | Build the `vpad` daemon |
| `probe` | Build the headless `vpad-sdl3-probe` test tool |
| `test` | Build and run the complete test suite |
| `check` | Alias for `test` |
| `clean` | Remove build outputs |
| `install` | Install binary, example config, systemd unit and udev rules |
| `uninstall` | Remove installed files |

`make test` must return a non-zero exit code if any test fails.

Since M0: `make probe` fails early with a clear message when `pkg-config`
cannot find `sdl3`; in that case `make all`/`make test` still work and the
probe-based tests report a skip (exit `77` convention). `make install`
currently installs the binary and the example config; the systemd unit and
udev rules join `install` with M4. Since M1 the fallback classification
rule `packaging/99-vpad.rules` is shipped in the repository (§10.1) but
not yet installed.

### 2.4 Source layout

```text
.
├── Makefile
├── AGENTS.md
├── README.md
├── .gitignore
├── .opencode/
│   └── PLANS.md
├── docs/
│   ├── RESEARCH.md
│   └── ARCHITECTURE.md
├── src/
│   ├── main.c
│   ├── config.c / config.h
│   ├── log.c / log.h
│   ├── identity.c / identity.h
│   ├── source.c / source.h
│   ├── source_evdev.c / source_evdev.h
│   ├── mapping.c / mapping.h
│   ├── slot.c / slot.h
│   ├── policy.c / policy.h
│   ├── sink.c / sink.h
│   ├── sink_uinput.c / sink_uinput.h
│   ├── ff.c / ff.h
│   └── util.c / util.h
├── tests/
│   ├── test.h
│   ├── test_main.c
│   ├── test_config.c
│   ├── test_util.c
│   ├── test_log.c
│   ├── test_identity.c
│   ├── test_mapping.c
│   ├── test_policy.c
│   ├── test_slot.c
│   ├── test_source.c
│   ├── test_sink.c
│   ├── test_ff.c
│   ├── run_tests.sh
│   ├── run_cli_tests.sh
│   ├── run_probe_tests.sh
│   └── tools/
│       └── vpad-sdl3-probe.c
└── packaging/
    ├── 99-vpad.rules         (M1 udev fallback classification)
    ├── vpad.service          (arrives with M4)
    ├── vpad.udev             (arrives with M4)
    └── vpad.ini.example
```

## 3. Runtime architecture

### 3.1 Data flow

```text
physical evdev device
        │  read + EVIOCGRAB
        ▼
  source_evdev  ──►  mapping profile  ──►  normalized gamepad_state
                                                    │
                                                    ▼
                                             slot_manager
                                                    │
                                                    ▼
                                             sink_uinput
                                                    │
                                                    ▼
                                  /dev/input/eventN (Xbox 360 pad)
```

Force feedback flows in the opposite direction:

```text
virtual pad FF upload/erase/play
        │
        ▼
     ff_bridge
        │  EVIOCSFF / EV_FF
        ▼
physical evdev device
```

### 3.2 Event loop

The daemon is single-threaded and uses `epoll`:

- evdev file descriptors for physical controllers;
- uinput file descriptor for FF control events;
- udev monitor or inotify descriptor for hotplug;
- `signalfd` for SIGINT/SIGTERM/SIGHUP;
- optional `timerfd` for reconnect/debounce retries.

No per-event heap allocation in the hot path. State changes are written to the
virtual pad as a batch followed by one `EV_SYN`/`SYN_REPORT`.

### 3.3 Component responsibilities

| Component | Responsibility |
| --- | --- |
| `config` | Parse/validate INI, resolve path, defaults |
| `identity` | Build composite physical identity from udev/sysfs |
| `source` | Abstract physical input source |
| `source_evdev` | Open/read/grab physical evdev device; resync state |
| `mapping` | Convert physical controls to normalized gamepad state |
| `slot` | Own N virtual pads and their bound sources |
| `policy` | Choose a slot for a source; first-free now, sticky/fixed later |
| `sink` | Abstract output device |
| `sink_uinput` | Create/emit Xbox 360 uinput device; handle FF callbacks |
| `ff` | Translate virtual FF effects to physical FF |
| `main` | CLI, signal handling, event loop, lifecycle |

### 3.4 Interfaces

```c
struct gamepad_state {
    uint32_t buttons;              /* bits per enum vpad_button_bit (source.h, M1) */
    int16_t  lx, ly;
    int16_t  rx, ry;
    uint8_t  lt, rt;
    int8_t   hat_x, hat_y;
    /* Future: accel/gyro, touchpad, battery. */
};

struct source_ops {
    int  (*open)(struct source *src, const char *path);
    int  (*read)(struct source *src, struct gamepad_state *out);
    int  (*set_rumble)(struct source *src, uint16_t strong, uint16_t weak);
    void (*close)(struct source *src);
};

struct sink_ops {
    int  (*create)(struct sink *snk, const struct sink_config *cfg);
    int  (*emit)(struct sink *snk, const struct gamepad_state *state);
    int  (*handle_ff)(struct sink *snk, struct ff_request *req);
    void (*destroy)(struct sink *snk);
};

struct policy_ops {
    int  (*on_source_added)(struct policy *pol, struct source *src);
    void (*on_source_removed)(struct policy *pol, struct source *src);
    int  (*select_slot)(struct policy *pol, struct source *src);
};
```

The slot manager owns virtual pads; the policy only selects an index. This keeps
future policies independent of uinput and mapping code.

M1 pins two supporting shapes around these interfaces (`src/sink.h`,
`src/slot.h`):

```c
struct sink_config {                 /* per-pad identity + creation inputs */
    uint16_t vendor, product, version;
    char name[64];
    char phys[64];
    const char *device_node;         /* backend node override (e.g. an
                                      * alternative uinput node); NULL =
                                      * backend default */
};

struct sink_backend {                /* factory the slot manager uses */
    const struct sink_ops *ops;
    size_t object_size;              /* >= sizeof(struct sink) */
};
```

The slot manager allocates one backend object per slot with `calloc`
(startup only), sets `ops`, fills `sink_config` per §5.1 and calls
`create`. Public entry points: `slot_manager_init_backend()` (explicit
backend, also the deterministic fault-injection seam used by tests),
`slot_manager_init()` (uinput convenience wrapper),
`slot_manager_emit_neutral()` and `slot_manager_shutdown()`.

## 4. Configuration

### 4.1 Path resolution

Priority:

1. `--config <path>`
2. `VPAD_CONFIG` environment variable
3. `$XDG_CONFIG_HOME/vpad/vpad.ini`
4. `$HOME/.config/vpad/vpad.ini`
5. `/etc/vpad/vpad.ini`

Recommended default for a user service: `~/.config/vpad/vpad.ini`.
Recommended for a system service: `/etc/vpad/vpad.ini`.

The daemon must fail with a clear error if an explicitly requested config file
does not exist. If no config exists at all, use built-in defaults and log a
notice.

### 4.2 INI schema

Use a simple INI parser (for example `inih`) or an equivalent small C parser.
Section names are case-sensitive. Keys are case-insensitive. Unknown keys are
warnings, not fatal errors. Invalid values are fatal with file/line context.

Example:

```ini
[general]
slots = 1
log_level = info
# auto_bind = first-free

[slot1]
bind = first-free
profile = auto

# Optional per-unit binding for future sticky/fixed policies:
# [device "uniq:aa:bb:cc:dd:ee:ff"]
# slot = 1
# profile = dualshock4

[profile:xbox360]
match = vidpid:045e:028e

a = BTN_SOUTH
b = BTN_EAST
x = BTN_NORTH
y = BTN_WEST
lb = BTN_TL
rb = BTN_TR
back = BTN_SELECT
start = BTN_START
guide = BTN_MODE
ls = BTN_THUMBL
rs = BTN_THUMBR

dpad_up = ABS_HAT0Y:-1
dpad_down = ABS_HAT0Y:1
dpad_left = ABS_HAT0X:-1
dpad_right = ABS_HAT0X:1

left_x = ABS_X
left_y = ABS_Y
right_x = ABS_RX
right_y = ABS_RY
lt = ABS_Z
rt = ABS_RZ

[profile:dualshock4]
match = vidpid:054c:09cc

a = BTN_SOUTH
b = BTN_EAST
x = BTN_NORTH
y = BTN_WEST
lb = BTN_TL
rb = BTN_TR
back = BTN_SELECT
start = BTN_START
guide = BTN_MODE
ls = BTN_THUMBL
rs = BTN_THUMBR
dpad_up = ABS_HAT0Y:-1
dpad_down = ABS_HAT0Y:1
dpad_left = ABS_HAT0X:-1
dpad_right = ABS_HAT0X:1
left_x = ABS_X
left_y = ABS_Y
right_x = ABS_RX
right_y = ABS_RY
lt = ABS_Z
rt = ABS_RZ
lt_button = BTN_TL2
rt_button = BTN_TR2

[profile:generic]
# Fallback based on standard evdev codes.
a = BTN_SOUTH
b = BTN_EAST
x = BTN_NORTH
y = BTN_WEST
lb = BTN_TL
rb = BTN_TR
back = BTN_SELECT
start = BTN_START
guide = BTN_MODE
ls = BTN_THUMBL
rs = BTN_THUMBR
dpad_up = ABS_HAT0Y:-1
dpad_down = ABS_HAT0Y:1
dpad_left = ABS_HAT0X:-1
dpad_right = ABS_HAT0X:1
left_x = ABS_X
left_y = ABS_Y
right_x = ABS_RX
right_y = ABS_RY
lt = ABS_Z
rt = ABS_RZ
```

### 4.3 Mapping values

Values are symbolic evdev names, never raw numbers:

- Buttons: `BTN_SOUTH`, `BTN_EAST`, `BTN_NORTH`, `BTN_WEST`, `BTN_TL`, etc.
- Axes: `ABS_X`, `ABS_Y`, `ABS_RX`, `ABS_RY`, `ABS_Z`, `ABS_RZ`.
- Hats: `ABS_HAT0X:-1`, `ABS_HAT0X:1`, `ABS_HAT0Y:-1`, `ABS_HAT0Y:1`.
- `none` for an unmapped control.
- Comma-separated lists for multiple physical inputs to one virtual control:
  `a = BTN_SOUTH, BTN_A`.

Supported virtual controls:

- buttons: `a`, `b`, `x`, `y`, `lb`, `rb`, `back`, `start`, `guide`, `ls`, `rs`;
- dpad: `dpad_up`, `dpad_down`, `dpad_left`, `dpad_right`;
- sticks: `left_x`, `left_y`, `right_x`, `right_y`;
- triggers: `lt`, `rt` (analog) and `lt_button`, `rt_button` (digital fallback).

Axis options (optional, per axis):

```ini
left_x_invert = false
left_x_min = -32768
left_x_max = 32767
left_x_deadzone = 0
```

Trigger options:

```ini
lt_min = 0
lt_max = 255
```

Missing physical controls map to neutral values. All virtual pads always expose
the full Xbox 360 capability set regardless of the physical controller.

### 4.4 Device identity syntax

`[device "..."]` sections use composite identity strings:

```ini
[device "uniq:aa:bb:cc:dd:ee:ff"]
[device "serial:ABC123"]
[device "path:usb-0000:00:14.0-1/input0"]
[device "vidpid:054c:09cc"]
[device "name:DualShock 4"]
```

Identity precedence for a connected device:

1. `uniq` (Bluetooth MAC);
2. USB serial;
3. physical path;
4. VID/PID + name;
5. session connection order.

`vpad discover` must print all available identity candidates and the generated
canonical key.

### 4.5 M0 implementation notes

Pinned down while implementing M0 (`src/config.c`, `src/main.c`):

- CLI exit codes: `0` success, `1` runtime or configuration failure,
  `2` usage error.
- Explicit vs. implicit sources: both `--config` and `VPAD_CONFIG` are
  explicit. If an explicit file cannot be opened, v-pad exits `1` with a
  message naming the file. Implicit candidates (`$XDG_CONFIG_HOME`,
  `$HOME/.config`, `/etc`) are skipped silently when absent; if none exists,
  built-in defaults apply and an informational notice is logged.
- Relative `XDG_CONFIG_HOME` values are ignored with a warning (XDG requires
  absolute paths).
- INI grammar: full-line comments start with `#` or `;`; the first `=`
  splits key/value; empty keys or values are fatal; duplicate keys within a
  section and duplicate `[slotN]`, `[profile:...]` or `[device "..."]`
  sections are fatal; all fatal diagnostics carry file and 1-based line.
- Accepted keys in M0: `[general]` `slots` (integer 1..16), `log_level`
  (`error|warn|info|debug|trace`), `auto_bind`; `[slotN]` `bind`, `profile`;
  `[device "..."]` `slot`, `profile`. `bind`/`auto_bind` accept
  `first-free`, `sticky` and `fixed`; the latter two parse now, warn as not
  yet implemented (M5) and fall back to first-free at runtime.
- Profile names and `profile =` references must match `[A-Za-z0-9._-]+` or
  be `auto`; a reference without a matching `[profile:...]` section is fatal
  (validated after the whole file, so forward references are allowed).
- `[profile:...]` bodies are parsed but their control keys are validated by
  the mapping module in M3; `[device "..."]` bodies are parsed and their
  `slot`/`profile` keys validated in M0.
- Unknown keys and unknown sections warn (counted in the config's warning
  counter and shown by `vpad --check-config`) without failing.
- `vpad --check-config` prints the resolved path (or
  `config file: none (built-in defaults)`), then `slots`, `log_level`,
  `auto_bind`, one line per slot with effective bind/profile, the declared
  profiles and device keys, and the warning count.

## 5. Virtual devices

### 5.1 Identity

Each slot creates an Xbox 360-compatible uinput device:

```c
id.bustype = BUS_USB;
id.vendor  = 0x045e;
id.product = 0x028e;
id.version = 0x0114 + slot_index;
snprintf(name, "v-pad Slot %zu", slot_index + 1);
UI_SET_PHYS("vpad/slotN");
```

Do not offset the product ID. A unique version and name keep the SDL GUID unique
while preserving the Xbox 360 mapping. See `RESEARCH.md` §6.

### 5.2 Capabilities

- `EV_KEY`:
  `BTN_SOUTH`, `BTN_EAST`, `BTN_NORTH`, `BTN_WEST`, `BTN_TL`, `BTN_TR`,
  `BTN_SELECT`, `BTN_START`, `BTN_MODE`, `BTN_THUMBL`, `BTN_THUMBR`.
- `EV_ABS`:
  - `ABS_X`, `ABS_Y`, `ABS_RX`, `ABS_RY`: `-32768..32767`;
  - `ABS_Z`, `ABS_RZ`: `0..255`;
  - `ABS_HAT0X`, `ABS_HAT0Y`: `-1..1`.
- `EV_FF` with `FF_RUMBLE`.
- `ff_effects_max` set to a reasonable limit (for example 16).
- `UI_ABS_SETUP` for absinfo.
- `EV_SYN` after every batch.

Pinned in M1: every axis gets `fuzz = 0`, `flat = 0`, `resolution = 1`
and an initial `value` of 0 (neutral); there is no kernel-side deadzone,
consumers apply their own. `ff_effects_max = 16`.

### 5.3 Lifetime

- Create all configured virtual pads at startup, in slot order.
- Keep them alive for the daemon lifetime.
- On physical disconnect, emit neutral state and keep the virtual pad.
- Do not destroy/recreate individual pads during normal operation.
- On daemon exit, destroy pads cleanly with `UI_DEV_DESTROY`.

### 5.4 M1 implementation notes

Pinned down while implementing M1 (`src/sink_uinput.c`, `src/slot.c`,
`src/main.c`):

- Startup sequence: load config → create pads in slot order (slot 1
  first) → emit one full neutral state report per pad → block in an
  `epoll` loop on a `signalfd` for SIGINT/SIGTERM (blocked process-wide
  with `sigprocmask` before the fd exists) → destroy all pads in reverse
  slot order (`UI_DEV_DESTROY` + `close`). M1 registers no other fds;
  source and hotplug fds arrive in M2.
- Per-pad uinput creation order: open the node with
  `O_WRONLY | O_NONBLOCK | O_CLOEXEC` → `UI_SET_EVBIT` (EV_KEY, EV_ABS,
  EV_FF) → `UI_SET_KEYBIT` (11 buttons) → `UI_SET_ABSBIT` (8 axes) →
  `UI_SET_FFBIT` (`FF_RUMBLE`) → `UI_DEV_SETUP` (name, `BUS_USB` id,
  `ff_effects_max = 16`) → `UI_ABS_SETUP` per axis → `UI_SET_PHYS` →
  `UI_DEV_CREATE`. Any failure closes the fd, logs the failing ioctl and
  node, and aborts startup.
- Partial creation failure rolls back: `slot_manager_init_backend()`
  destroys every already-created pad and leaves all slot pad pointers
  NULL before returning the error.
- "Nonzero neutral state" is implemented as one full non-empty state
  report per pad at startup: a single batch of 20 `input_event` records
  (all 11 button codes released, all 8 axis codes at center/zero) plus
  one `SYN_REPORT`, so every consumer observes an explicit baseline.
- `emit()` writes the full state, not a diff, followed by one
  `SYN_REPORT`; the batch is stack-allocated (no hot-path heap). A
  diff-based emit is a possible M2 optimization.
- FF: `EV_FF`/`FF_RUMBLE`/`ff_effects_max` are advertised, but the
  uinput fd is never read before M4, so uploaded effects are never
  consumed. An application uploading an FF effect may block until the
  M4 bridge acknowledges uploads (see RESEARCH §9); M1 pads must not be
  used with rumble enabled.
- CLI test aids: `--once` (create pads, emit neutral, destroy, exit 0)
  and `--uinput-path <node>` (override `/dev/uinput`; lets tests inject
  open/ioctl failures deterministically).
- udev fallback: `packaging/99-vpad.rules` sets `ID_INPUT_JOYSTICK=1`
  for `ATTRS{name}=="v-pad Slot *"`; shipped since M1, installed by
  `make install` from M4 (§10.1).
- Tests locate the created `/dev/input/eventN` node by scanning
  `/dev/input` and matching `EVIOCGNAME`, because udev creates and
  removes nodes asynchronously.

## 6. Slot and binding policy

### 6.1 First-free policy (initial)

- On source added, choose the lowest slot with no bound source.
- If no free slot, log a warning and ignore the source.
- On source removed, clear the binding but keep the virtual pad.
- On reconnect, the controller gets the lowest free slot.

### 6.2 Future policies

- `sticky`: remember identity → slot and reclaim it on reconnect.
- `fixed`: `.ini` pins identity → slot.
- `promote`: a newly connected controller becomes Slot 1.

All policies implement the same `policy_ops` interface.

## 7. Force feedback

Implementation requirements:

- Enable `EV_FF`/`FF_RUMBLE` and `ff_effects_max`.
- Read `EV_UINPUT` events from the uinput fd.
- On `UI_FF_UPLOAD`:
  - `UI_BEGIN_FF_UPLOAD`;
  - translate/copy the effect to the bound physical device via `EVIOCSFF`;
  - `UI_END_FF_UPLOAD` with the result.
- On `UI_FF_ERASE`:
  - erase on the physical device if supported;
  - acknowledge with `UI_END_FF_ERASE`.
- Forward play/stop `EV_FF` events to the physical device.
- If the physical device does not support the effect type, fall back to
  `FF_RUMBLE` or ignore.
- If no physical device is bound, acknowledge and discard.

## 8. Physical device handling

### 8.1 Open and identify

- Enumerate joystick-class evdev devices.
- Read `EVIOCGNAME`, `EVIOCGID`, `EVIOCGPHYS`, `EVIOCGUNIQ`, and capabilities.
- Skip:
  - the daemon's own `v-pad Slot *` devices;
  - Steam virtual pads (`28de:11ff`);
  - non-joystick devices.
- Build composite identity and match a profile.

### 8.2 Exclusive access

- Open with `O_RDWR | O_NONBLOCK`.
- Call `EVIOCGRAB` after a successful open.
- If grab fails, log and either continue without grab (config option) or skip the
  device. Default: skip and warn.
- Release the grab on close.

`EVIOCGRAB` does not hide the device from hidraw/hidapi. Test physical controllers
for this and document any limitation.

### 8.3 Event processing

- Set `EVIOCSCLOCKID(CLOCK_MONOTONIC)`.
- Handle `SYN_DROPPED` by resyncing:
  - `EVIOCGKEY` for buttons;
  - `EVIOCGABS` for axes.
- Ignore unsupported codes.
- Normalize values through the active mapping profile.
- Emit one batch per `SYN_REPORT`.

### 8.4 Disconnect

- Emit neutral state to the virtual pad.
- Close evdev fd.
- Clear slot binding.
- Do not destroy the virtual pad.

## 9. Errors and logging

Use a small leveled logger (`error`, `warn`, `info`, `debug`, `trace`).

Fatal startup errors:

- config parse error for an explicitly requested file;
- no access to `/dev/uinput`;
- failure to create a virtual pad;
- invalid `slots` value.

Non-fatal runtime errors:

- permission failure opening a physical device (warn, retry on next hotplug);
- `EVIOCGRAB` failure (warn; configurable behavior);
- unknown evdev code (debug);
- FF translation failure (debug/warn);
- source disappears mid-read (info).

The daemon must exit cleanly on SIGINT/SIGTERM and destroy all virtual devices.

## 10. Permissions and packaging

### 10.1 udev

Ship rules that:

- grant a `vpad` group or `uaccess` access to `/dev/uinput`;
- grant the same group access to joystick-class input devices;
- optionally set `ID_INPUT_JOYSTICK=1` for `v-pad Slot *` as a fallback.

Example (to be refined during packaging):

```udev
KERNEL=="uinput", SUBSYSTEM=="misc", GROUP="vpad", MODE="0660"
SUBSYSTEM=="input", ENV{ID_INPUT_JOYSTICK}=="1", GROUP="vpad", MODE="0660"
SUBSYSTEM=="input", ATTRS{name}=="v-pad Slot *", ENV{ID_INPUT_JOYSTICK}="1"
```

Do not make `/dev/uinput` world-writable.

Since M1 the repository ships the classification fallback rule as
`packaging/99-vpad.rules` (the `ID_INPUT_JOYSTICK` line above). The
group-access rules and `make install` wiring arrive with M4.

### 10.2 systemd

Provide a user service (`vpad.service`) with:

- `Restart=always`;
- `RestartSec=1`;
- `After=graphical-session.target`;
- suitable sandboxing where possible.

A system service variant may read `/etc/vpad/vpad.ini`.

## 11. Steam integration

v-pad does not implement a Steam backend. It exposes standard Xbox 360 evdev
pads, which Steam and Proton already consume.

Operational requirements:

- Ignore Steam virtual pads (`28de:11ff`) when enumerating sources.
- Provide `vpad doctor` to detect Steam virtual pads and print guidance.
- Document per-game Steam Input settings:
  - disable Steam Input for Cemu/PCSX2/non-Steam legacy games;
  - enable it for Steam Input API-only games;
  - set the Desktop Layout to the Gamepad template.
- Never edit Steam's undocumented config files automatically.

## 12. Testing strategy

Every feature must have tests for:

1. the successful path;
2. at least one error/invalid-input path.

### 12.1 Unit tests

No hardware required:

- config path resolution and precedence;
- INI parsing, defaults, unknown keys, invalid values, line numbers;
- mapping of buttons, axes, hats, triggers, inverted axes, deadzones;
- composite identity parsing/matching;
- first-free policy selection, no-free-slot, disconnect/reconnect;
- neutral state generation;
- FF request translation logic where isolated from the kernel.

### 12.2 Integration tests

Require `/dev/input`-class access and may be skipped when unavailable:

- create one virtual pad, verify capabilities and identity via evdev ioctls;
- create multiple pads, verify unique names/versions/GUIDs;
- verify SDL sees the pad as a gamepad with the Xbox 360 mapping, using
  `vpad-sdl3-probe`;
- verify forwarded input and the neutral state on source disconnect with
  `vpad-sdl3-probe watch --json`;
- verify daemon clean shutdown destroys devices.

Since M1 the first, second (via `--once` with `slots = 2`) and last items
are automated: `tests/test_sink.c` (identity, capability bitmaps,
absinfo, event read-back, `UI_DEV_DESTROY` → `ENODEV`),
`tests/test_slot.c` (slot order and rollback through a deterministic
fake backend, plus a real-uinput variant) and the CLI suite (creation
order logs, SIGTERM shutdown, uinput error paths). The SDL3 probe item
runs through `run_probe_tests.sh` against a live daemon. All hardware-
dependent tests exit `77` (skip) when `/dev/uinput` or SDL3 is
unavailable.

Tests must skip with a clear message, not fail, when the environment lacks
permissions or hardware.

### 12.2.1 SDL3 probe

`tests/tools/vpad-sdl3-probe.c` is a headless, test-only SDL3 consumer. It is
the automated stand-in for Cemu and PCSX2, which both use SDL3 `SDL_Gamepad`.

Requirements:

- initialize only gamepad/haptic subsystems; never video, audio or a window;
- enumerate with `SDL_GetGamepads()` and report name, GUID, VID, PID, product
  version, type, path and mapping, including the per-GUID ordinal used by
  Cemu's controller identity;
- provide `list`, `info`, `watch`, `rumble` and `assert` commands;
- `assert` supports count, name, GUID, VID/PID/version, Xbox mapping and unique
  GUID/version checks, with `--json` output and a timeout for hotplug;
- exit `0` on pass, `1` on assertion failure, `2` on usage error and `77` when
  SDL3 or device access is unavailable.

Build with `make probe` using `pkg-config sdl3`. Link the system SDL3 library;
do not add SDL as a git submodule. When SDL3 is absent the target fails with
a clear message and probe-based tests skip (exit `77`).

M0 status of the probe: argument validation runs before any SDL call, so the
usage-error path (exit `2`) is testable everywhere. `list`, `info` and
`assert` (count, name, GUID, VID/PID/version, `--unique`, `--json`,
`--timeout`, and a heuristic `--xbox-mapping` check that the SDL mapping
string places A on button 0 and X on button 2) are implemented. `watch` and
`rumble` exist as CLI stubs that validate their arguments and report
themselves as not implemented until M2 and M4 respectively.

### 12.3 Manual test matrix

- `evtest`, `jstest`, `vpad-sdl3-probe list`/`watch`, `fftest`;
- Cemu: `SDLController` lists the pad and buttons map;
- PCSX2: automatic mapping and rumble;
- Steam: native game, Proton game, non-Steam emulator, SIAPI game;
- SteamOS/Steam Deck: user service and controller access;
- four physical controllers of different models;
- suspend/resume and hotplug.

## 13. Coding conventions

- C17 only.
- One public header per module; no implementation details in headers.
- No global mutable state beyond the daemon context.
- Check every syscall; return negative errno-style codes or a project-specific
  error enum consistently.
- Avoid `assert()` for runtime error handling; use it only for internal
  invariants in tests/debug builds.
- No dynamic allocation in the event hot path.
- Use `size_t`, fixed-width integer types, and explicit casts.
- Prefer `snprintf`, `strtol` with error checking, and bounded parsing.
- Keep mapping tables data-driven.
- Log reversible, actionable messages.

## 14. Future work

- Sticky and fixed slot policies.
- Multiple slots (four-player setups).
- DSU server for Cemu motion.
- `uhid` output backend for DS4/DualSense/Switch Pro identity, motion and
  touchpads.
- Per-application profiles.
- Control CLI/GUI (`vpad list`, `vpad discover`, `vpad doctor`, `vpad reload`).
- Persistent virtual devices across daemon restarts via a small kernel sink.
