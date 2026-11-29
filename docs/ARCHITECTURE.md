# vpad Architecture

## 1. Summary

vpad is a userspace C daemon that exposes persistent virtual Xbox 360 gamepads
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
- Build with **GCC 12 or newer** and `make`.
- C17, no C++.

See `docs/RESEARCH.md` for the evidence behind these decisions.

## 2. Build and toolchain

### 2.1 Required toolchain

- **GCC**, major version 12 or newer (clang is rejected).
- GNU `make`.
- Linux kernel headers (`linux/input.h`, `linux/uinput.h`).
- Optional: `libudev` development headers for hotplug/enumeration.
- Optional for the test suite: `pkg-config` and **SDL3 development headers**
  (`SDL3-devel`). The SDL tests use the system SDL3 library; SDL is **not**
  vendored as a git submodule.

The Makefile defaults to `CC ?= gcc-16` and falls back to plain `gcc` when
`gcc-16` is not installed. It must fail early if the compiler is not GCC
major version 12 or newer. The guard verifies `__GNUC__ >= 12` (and rejects
anything defining `__clang__`) via `$(CC) -E -dM`, so a compiler reporting an
older major version, or not being GCC at all, stops the build with a
clear message. `make clean` works even without a valid toolchain.

(GCC 16 was the developer's host compiler; the user relaxed the floor to
12 on 2026-11-20 so distro toolchains work unchanged.)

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

`make probe` fails early with a clear message when `pkg-config`
cannot find `sdl3`; in that case `make all`/`make test` still work and the
probe-based tests report a skip (exit `77` convention). `make install`
installs the binary, the example config, the udev rules, the systemd user
unit, the sysusers group definition and the group-setup helper script
(§10.1); with an empty `DESTDIR`
it also applies the group (`systemd-sysusers`), adds the installer's
users to it (§10.1), reloads the udev rules
and retriggers them on the existing devices, including the
`/dev/uinput` node (§10.1). The
fallback
classification rule `packaging/99-vpad.rules` is shipped in the repository
and installed by `make install` (§10.1).

Build outputs follow a fixed layout under `$(BUILD)` (`BUILD ?= build`):
object files and their `.d` dependency files under `$(BUILD)/objects/`
(mirroring the `src/` and `tests/` trees, e.g. `build/objects/core/log.o`),
and all binaries under `$(BUILD)/bin/` (`vpad`, `vpad-tests`,
`vpad-sdl3-probe`, `vpad-fake-source`). The optional kernel sink module
is staged and built entirely under `$(BUILD)/kernel/` (`make kernel`
copies `src/kernel/` sources there with a generated `Kbuild` fragment,
so the `.ko` lands at `build/kernel/vpad_ctl.ko`). Packaging scripts
point `BUILD` at a dedicated directory and follow the same layout.

### 2.4 Source layout

```text
.
├── Makefile
├── VERSION                 (release version, single source of truth)
├── LICENSE                 (MIT)
├── AGENTS.md
├── README.md
├── .gitignore
├── .github/
│   └── workflows/release.yml   (manual release pipeline, §10.3)
├── docs/
│   ├── RESEARCH.md
│   ├── ARCHITECTURE.md
│   └── PLAN.md
├── src/
│   ├── core/
│   │   ├── main.c
│   │   ├── log.c / log.h
│   │   └── util.c / util.h
│   ├── config/
│   │   └── config.c / config.h
│   ├── physical/
│   │   ├── source.c / source.h
│   │   ├── source_evdev.c / source_evdev.h
│   │   ├── hotplug.c / hotplug.h
│   │   └── mapping.c / mapping.h
│   ├── virtual/
│   │   ├── sink.c / sink.h
│   │   ├── sink_uinput.c / sink_uinput.h
│   │   ├── identity.c / identity.h
│   │   └── ff.c / ff.h
│   ├── binding/
│   │   ├── slot.c / slot.h
│   │   └── policy.c / policy.h
│   ├── control/
│   │   └── ipc.c / ipc.h
│   └── kernel/
│       ├── vpad_ctl.c        (optional sink module, built by kbuild)
│       └── vpad_ctl_uapi.h   (shared uAPI header)
├── tests/
│   ├── test.h
│   ├── test_main.c
│   ├── test_config.c
│   ├── test_util.c
│   ├── test_log.c
│   ├── test_identity.c
│   ├── test_hotplug.c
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
│       ├── vpad-sdl3-probe.c
│       ├── vpad-fake-source.c   (headless fake physical gamepad)
│       └── vpad-sink-ctl.c      (kernel sink query/destroy tool)
└── packaging/
    ├── 99-vpad.rules         (udev fallback classification + group access)
    ├── vpad.service          (systemd user service)
    ├── vpad.sysusers         (sysusers group definition)
    ├── vpad-group-setup.sh   (adds installer/human users to the vpad group, §10.1)
    ├── vpad.ini.example
    ├── build-dist.sh         (source tarball, §10.3)
    ├── build-deb.sh          (.deb builder, §10.3)
    ├── build-kmod-deb.sh     (vpad-dkms .deb builder, §10.4)
    ├── stage-kmod.sh         (module source staging, §10.4)
    ├── build-rpm.sh          (.rpm builder, §10.3)
    ├── vpad.spec             (RPM spec, §10.3)
    ├── vpad-kmod.spec        (akmod-vpad/kmod-vpad spec, §10.4)
    ├── build-arch.sh         (Arch package builder, §10.3)
    └── arch/
        ├── vpad/PKGBUILD.in          (daemon PKGBUILD template, §10.3)
        └── vpad-dkms/                (kernel module PKGBUILD + .install, §10.4)
            ├── PKGBUILD.in
            └── vpad-dkms.install.in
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
| `policy` | Choose a slot for a source; first-free, sticky, fixed (§6) |
| `sink` | Abstract output device |
| `sink_uinput` | Create/emit Xbox 360 uinput device; handle FF callbacks |
| `ff` | Translate virtual FF effects to physical FF |
| `config_edit` | Merge/upsert `[device]`/`[profile:]` sections in INI text |
| `wizard` | `vpad map` interactive mapping state machine |
| `keyinput` | `vpad map` stdin command seam (tty single-key / piped lines) |
| `main` | CLI, signal handling, event loop, lifecycle |

### 3.4 Interfaces

```c
struct gamepad_state {
    uint32_t buttons;              /* bits per enum vpad_button_bit (source.h) */
    int16_t  lx, ly;
    int16_t  rx, ry;
    uint8_t  lt, rt;
    int8_t   hat_x, hat_y;
    /* Future: accel/gyro, touchpad, battery. */
};

struct source_ops {
    int  (*open)(struct source *src, const char *path);
    int  (*read)(struct source *src, struct gamepad_state *out);
    /* Force feedback (§5.5): upload stores the assigned physical
     * effect id through out_id; erase removes it; play drives it.
     * Any of the three may be NULL (dispatcher returns -ENOTSUP). */
    int  (*ff_upload)(struct source *src, const struct ff_effect *effect,
                      int16_t *out_id);
    int  (*ff_erase)(struct source *src, int16_t effect_id);
    int  (*ff_play)(struct source *src, int16_t effect_id, bool on);
    /* Map lease (§4.6): suspend releases the exclusive EVIOCGRAB without
     * closing the device or dropping the slot binding; resume re-grabs,
     * drains buffered events and resyncs state. Either may be NULL
     * (dispatcher returns -ENOTSUP). */
    int  (*suspend)(struct source *src);
    int  (*resume)(struct source *src);
    void (*close)(struct source *src);
};

struct sink_ops {
    int  (*create)(struct sink *snk, const struct sink_config *cfg);
    int  (*emit)(struct sink *snk, const struct gamepad_state *state);
    /* FF control plumbing (§5.5): ff_fd is the readable control fd
     * the daemon polls (-1 when the backend has none); service_ff
     * drains pending FF control events and applies them to the slot's
     * ff_bridge. Both may be NULL. */
    int  (*ff_fd)(const struct sink *snk);
    int  (*service_ff)(struct sink *snk, struct ff_bridge *bridge);
    void (*destroy)(struct sink *snk);
};

struct policy_ctx {                /* per-event identity context (§6.2) */
    const struct vpad_device_info *info;  /* NULL = no identity known */
    const char *canonical_key;            /* §4.4 key, "" when none */
};

struct policy_ops {
    int  (*on_source_added)(struct policy *pol, struct source *src,
                            const struct policy_ctx *pctx);
    void (*on_source_removed)(struct policy *pol, struct source *src);
    int  (*select_slot)(struct policy *pol, const struct source *src,
                        const struct policy_ctx *pctx);
};
```

The slot manager owns virtual pads; the policy only selects an index. This keeps
future policies independent of uinput and mapping code.

Two supporting shapes are pinned around these interfaces (`src/virtual/sink.h`,
`src/binding/slot.h`):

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

The remaining source/mapping/hotplug/policy contracts are pinned in
`src/physical/source_evdev.c`, `src/physical/mapping.h`, `src/physical/hotplug.h` and `src/binding/policy.h`:

- `source_ops.read` returns the number of completed `SYN_REPORT` batches
  consumed by one call (>= 0) or negative errno (`-EAGAIN` nothing
  available, `-ENODEV` source gone). State accumulates in `src->state`
  across calls.
- `source_ops.suspend`/`resume` implement the map lease (§4.6): a
  suspend releases the kernel `EVIOCGRAB` (passing `NULL` — the kernel
  branches on the ioctl argument being NULL, not on `*arg`) and leaves
  the fd and slot binding intact; a resume re-grabs (bounded `EBUSY`
  retries), drains events queued while another process held the device
  and rebuilds `src->state` through the same `EVIOCGKEY`/`EVIOCGABS`
  path as `SYN_DROPPED`. Both are no-ops when nothing was grabbed, so
  the dispatchers return `-ENOTSUP` for backends without them.
- `mapping_apply(profile, ev_type, code, value, out)` keys on
  `(ev_type, code)` — the event type is part of the lookup key because
  evdev code spaces overlap (§8.5).
- `struct policy` carries `{ ops, slots, bind, cfg, sticky[] }`;
  `policy_init()` prepares an instance for `cfg->auto_bind`
  (`policy_init_first_free()` stays as the no-config convenience form).
  Policy callbacks return/select 0-based slot indices; the `slot_*` API
  is 1-based (§6.1); `select_slot` additionally reports `-EBUSY` for an
  occupied pin (§6.2).
- The `hotplug` module exposes `hotplug_init()` (udev monitor when built
  with `VPAD_HAVE_UDEV`, else inotify fallback),
  `hotplug_init_inotify()` as the deterministic test seam,
  `hotplug_fd()` for epoll registration and `hotplug_next()` decoding
  add/remove events for `/dev/input/event*` nodes.

The mapping/profile contracts are pinned in `src/virtual/identity.h`,
`src/physical/mapping.h`, `src/config/config.h` and `src/physical/source_evdev.h`:

- `identity_parse("scheme:pattern")` / `identity_matches(ref, dev)` /
  `identity_build_canonical(dev, out_key)` implement §4.4; matching is
  done against a `struct vpad_device_info` filled from an `evdev_probe`
  (`source_evdev_info_from_probe()`).
- A `struct mapping_profile` is a flat `{entries, n_entries}` table plus
  per-axis/per-trigger scaling. Config-loaded profiles copy their rows
  into the profile's own `storage` array (fixed size,
  `VCTRL_COUNT * VPAD_MAX_PROFILE_SOURCES`), so a profile object is
  self-contained and applying events performs no allocation and no
  string work.
- `mapping_profile_load(out, cfg, name)` resolves a declared
  `[profile:...]` section or the built-ins `default` / `generic`
  (`-ENOENT` otherwise). `mapping_select_profile(scratch, cfg,
  slot_ref, dev, &reason)` implements the full selection order of §8.6
  and returns either the caller-owned `scratch` (a fixed per-source
  table in the daemon context) or a static built-in.
- `source_evdev_set_profile()` swaps the active profile before the
  source is registered with epoll; `mapping_apply()` applies **all**
  entries matching `(type, code)` and hat-polarity rows only clear the
  hat axis when it currently holds their own polarity (composite hats).
- The query socket (`src/control/ipc.h`, §4.6) is a fixed-size
  `struct ipc_server` in the daemon context plus pure protocol helpers
  (`ipc_parse_request`, `ipc_format_status`, `ipc_parse_status`) that
  serialize/parse the versioned status table over a
  `struct vpad_status_snapshot` built from in-memory daemon state. The
  daemon captures each bound unit's canonical identity key
  (`identity_build_canonical`) at bind time so status serving performs
  no I/O.

The force feedback contracts are pinned in `src/virtual/ff.h`, `src/virtual/sink.h`,
`src/physical/source.h` (§5.5):

- `struct ff_bridge` is the per-slot effect table: a fixed
  `VPAD_FF_EFFECTS_MAX` (16) array indexed by the pad-side effect id
  (the id the kernel reserved on the virtual pad), each row holding the
  accepted effect type and the mapped physical effect id (`-1` = no
  physical counterpart). It is embedded in `struct vpad_slot`; no heap,
  no allocation in the FF hot path.
- `ff_translate_effect(in, caps, out)` is pure (no I/O) and implements
  the fallback rules of §5.5; `struct source_ff_caps`
  (`has_ff/has_rumble/has_constant/has_sine`) is filled from the
  source's `EVIOCGBIT(EV_FF)` probe bits at open time
  (`source_evdev_caps_from_probe`).
- The slot helpers `slot_ff_fd` / `slot_service_ff` expose each pad's
  control fd to the daemon's epoll loop (tag `EP_SLOT`); `slot_bind`
  attaches the bridge to the source, `slot_unbind` detaches it after
  erasing every mapped physical effect.
- `vpad doctor` implements the §12.4 environment health check with the
  pinned exit contract: 0 = no problems, 1 = problems found, 2 = usage.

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

A small hand-written INI parser (`src/config/config.c`). Section names are
case-sensitive. Keys are case-insensitive. Unknown keys are warnings, not
fatal errors. Invalid values are fatal with file/line context. The full
worked example lives in `packaging/vpad.ini.example`; the schema skeleton:

```ini
[general]
slots = 1                  # 1..16 virtual pads
log_level = info           # error|warn|info|debug|trace
# auto_bind = first-free   # first-free|sticky|fixed (§6.2)
# grab_failed = skip       # skip|continue (§8.2)
# sink = uinput            # uinput|kernel — persistent pads via vpad_ctl (§5.6)
# sink_path = /dev/vpad-ctl  # control-node override for the chosen sink

[slot1]
bind = first-free
profile = auto             # auto | declared name | default | generic

# Per-unit override/match (§4.4):
# [device "vidpid:054c:09cc"]
# profile = dualshock4     # wins over the slot profile for matching units
# slot = 1                 # pins the unit to a slot under every policy (§6.2)

[profile:name]             # name: [A-Za-z0-9._-]+
match = vidpid:045e:028e   # optional; comma list and/or repeated key (OR)
a = BTN_SOUTH              # control keys, §4.3
b = BTN_EAST, BTN_C        # lists feed one control from several codes
left_x = ABS_X
left_x_min = -4096         # per-axis/per-trigger options, §4.3
lt_button = BTN_TL2        # digital trigger target
```

`default` and `generic` are built-in profile names, always resolvable
without a section; a declared `[profile:default]` or `[profile:generic]`
shadows the built-in (with a warning). `profile =` references accept
`auto`, a declared name or a built-in name.

### 4.3 Mapping values

Values are symbolic evdev names, never raw numbers, resolved to
`(ev_type, code)` at config parse time (`mapping_lookup_code()`):

- Buttons: `BTN_SOUTH`, `BTN_EAST`, `BTN_NORTH`, `BTN_WEST`, `BTN_TL`, etc.
  `BTN_A/B/X/Y` are accepted spellings: in the kernel headers they are
  aliases of `BTN_SOUTH/EAST/NORTH/WEST` (§12 fact list, `docs/RESEARCH.md`
  §6.5), so no alias translation happens at runtime.
- Axes: `ABS_X`, `ABS_Y`, `ABS_RX`, `ABS_RY`, `ABS_Z`, `ABS_RZ`,
  `ABS_HAT0X`, `ABS_HAT0Y`, ... (lookup is case-insensitive).
- Hats with polarity: `ABS_HAT0X:-1`, `ABS_HAT0X:1`, `ABS_HAT0Y:-1`,
  `ABS_HAT0Y:1`. The control is pressed when `sign(value)` equals the
  polarity.
- `none` for an explicitly unmapped control (alone; cannot be mixed with
  codes in one list).
- Comma-separated lists for multiple physical inputs to one virtual
  control: `a = BTN_SOUTH, BTN_A`. Up to 8 codes per control. An unknown
  symbolic name is fatal with file/line context.

Supported virtual controls (data-driven table `control_names[]` in
`src/config/config.c`):

- buttons: `a`, `b`, `x`, `y`, `lb`, `rb`, `back`, `start`, `guide`, `ls`, `rs`;
- dpad: `dpad_up`, `dpad_down`, `dpad_left`, `dpad_right`;
- sticks: `left_x`, `left_y`, `right_x`, `right_y`;
- triggers: `lt`, `rt` (analog) and `lt_button`, `rt_button` (digital fallback).

Per-control source rules (validated at parse time):

- `dpad_*`: an `ABS_*` source requires an explicit polarity equal to the
  control's natural direction (`dpad_up = ABS_HAT0Y:-1`, down `:1`, left
  `:-1`, right `:1`); a `BTN_*` source takes no polarity token and gets
  the natural polarity implicitly (e.g. `BTN_DPAD_UP`). Two dpad controls
  of the same hat axis with different polarities may share one code;
  otherwise a `(type, code, polarity)` triple may only be mapped once per
  profile — duplicates are fatal and name both controls and lines.
- sticks: `ABS_*` sources only, no polarity token.
- `lt`/`rt`: any source; `EV_KEY` sources act digitally (pressed -> 255,
  released -> 0), `EV_ABS` sources are scaled.
- `lt_button`/`rt_button`: `BTN_*` sources only; they feed the same
  analog trigger target as `lt`/`rt`.
- plain buttons: `BTN_*` without polarity, or `ABS_*` with an explicit
  `:-1`/`:1` (pressed when the sign matches).

Axis options (optional, per stick axis; applied in this order):

```ini
left_x_min = -32768        # physical input range (input clamped to it)
left_x_max = 32767
left_x_invert = false      # negate after scaling (then clamp)
left_x_deadzone = 0        # |out| <= dz -> 0, normalized units 0..32767
```

Scaling: `out = (clamp(v, min, max) - min) * 65535 / (max - min) - 32768`
(int64 intermediates). `min >= max` is fatal. Because the virtual range
is asymmetric (`-32768..32767`), an inverted axis saturates at `+32767`.

Trigger options:

```ini
lt_min = 0
lt_max = 255
```

Scaling: `out = (clamp(v, min, max) - min) * 255 / (max - min)`, `0..255`.
`min >= max` is fatal. Trigger sources may be `EV_KEY` (digital: pressed
-> 255) or `EV_ABS` (scaled).

Missing physical controls map to neutral values. All virtual pads always expose
the full Xbox 360 capability set regardless of the physical controller.

### 4.4 Device identity syntax

Identity keys — used by `[device "..."]` section headers and by profile
`match =` tokens — share one grammar (`identity_parse()`):
`scheme:pattern` with scheme one of `uniq`, `serial`, `path`, `vidpid`,
`name` (case-insensitive scheme; unknown scheme is fatal).

```ini
[device "uniq:aa:bb:cc:dd:ee:ff"]     # EVIOCGUNIQ (Bluetooth MAC / driver id)
[device "serial:ABC123"]              # USB serial: udev-only, see below
[device "path:usb-0:1.14:*/input/event*"]  # EVIOCGPHYS
[device "vidpid:054c:09cc"]           # EVIOCGID, normalized vvvv:pppp
[device "name:DualShock 4"]           # EVIOCGNAME
```

String schemes (`uniq`, `path`, `name`) match case-insensitively with
the glob wildcards `*` (any run) and `?` (exactly one char); no escapes
and no character classes. An absent identity string never matches.
`vidpid:` requires 1..4 hex digits per part and normalizes to lowercase
`vvvv:pppp`; matching is exact vendor/product equality.

`serial:` reads the USB serial string, which plain evdev ioctls do not
expose (only udev does); until a udev-backed identity source is wired
in, a `serial:` key never matches on the evdev-only path
(`docs/RESEARCH.md` §6.5). It is accepted by the parser so configs stay
forward-compatible, and `vpad discover` says so.

Section matching (`config_match_device()`): among all `[device]`
sections that match the live unit, the highest-precedence scheme wins —
`uniq > serial > path > vidpid > name`; ties resolve to the first
declared section. A matching section's `profile =` overrides the slot
profile for that unit (§8.6).

Canonical key (`identity_build_canonical()`, printed by
`vpad discover`): `uniq:` if present, else `path:` if present, else
`vidpid:`; when no identity source is available at all (no uniq, no
phys, `0000:0000`) there is no canonical key (`-ENODATA`).

### 4.5 Configuration implementation notes

Pinned down in the config implementation (`src/config/config.c`, `src/virtual/identity.c`,
`src/physical/mapping.c`, `src/core/main.c`):

- CLI exit codes: `0` success, `1` runtime or configuration failure,
  `2` usage error.
- Explicit vs. implicit sources: both `--config` and `VPAD_CONFIG` are
  explicit. If an explicit file cannot be opened, vpad exits `1` with a
  message naming the file. Implicit candidates (`$XDG_CONFIG_HOME`,
  `$HOME/.config`, `/etc`) are skipped silently when absent; if none exists,
  built-in defaults apply and an informational notice is logged.
- Relative `XDG_CONFIG_HOME` values are ignored with a warning (XDG requires
  absolute paths).
- INI grammar: full-line comments start with `#` or `;`; the first `=`
  splits key/value; empty keys or values are fatal; duplicate keys within a
  section and duplicate `[slotN]`, `[profile:...]` or `[device "..."]`
  sections are fatal; all fatal diagnostics carry file and 1-based line.
  Inside `[profile:...]`, `match` is the only key that may repeat (its
  tokens accumulate with OR semantics).
- Accepted keys in `[general]`: `slots` (integer 1..16), `log_level`
  (`error|warn|info|debug|trace`), `auto_bind`
  (`first-free|sticky|fixed`, all live, §6.2), `grab_failed`
  (`skip|continue`, §8.2), `socket` (absolute path with at most 107
  characters or `none`; daemon query socket, §4.6), `sink`
  (`uinput|kernel`, kernel sink §5.6, default `uinput`), `sink_path`
  (absolute device-node path with at most 107 characters; backend
  control node override, default `/dev/uinput` or `/dev/vpad-ctl`
  depending on `sink`).
- Accepted keys in `[slotN]`: `bind` (parsed; warns when set to a
  non-default value because per-slot policies are not effective yet —
  `auto_bind` selects the policy for all slots), `profile`.
- Accepted keys in `[device "..."]`: `slot` (1..16; pins the unit to a
  slot under every bind policy, §6.2; a pin above `slots` warns at
  daemon start and is ignored), `profile`. The section key
  itself must parse as an identity key (§4.4) — otherwise fatal. Duplicate
  device keys are fatal.
- Accepted keys in `[profile:...]` (fully validated):
  `match` plus every control of §4.3 and every option of §4.3. An unknown
  control/option key, an unknown symbolic evdev name, a bad polarity, a
  bad match token, an out-of-range option value, `min >= max` or a
  duplicate physical code are fatal with file/line. A declared profile
  named `default` or `generic` shadows the built-in with a warning.
- Profile names and `profile =` references must match `[A-Za-z0-9._-]+` or
  be `auto`; `default` and `generic` are always valid references. A
  reference with no declared section and no built-in of that name is
  fatal (validated after the whole file, so forward references are
  allowed).
- Unknown keys and unknown sections warn (counted in the config's warning
  counter and shown by `vpad --check-config`) without failing.
- `vpad --check-config` and `vpad list` print the resolved path (or
  `config file: none (built-in defaults)`), then `slots`, `log_level`,
  `auto_bind`, `grab_failed`, `sink`, the effective query socket
  (`query socket = <path>` or `(disabled)`, §4.6), one line per slot with
  effective bind/profile, the declared profiles with their match tokens
  and mapped control counts, the built-in profile names, the device
  sections with their slot/profile keys, and the warning count.

### 4.6 Daemon query socket and the live-status protocol

The daemon serves a read-only status table over an AF_UNIX
`SOCK_STREAM` listener so `vpad list` (and other tools) can see the live
slot/binding state. The wire format is versioned; the current version is
**1** (`VPAD_IPC_PROTO_VERSION`, `src/control/ipc.h`). Implementation:
`src/control/ipc.c`, wired into the single epoll loop in `src/core/main.c` — no
threads, no heap allocation on the serving path (fixed request/response
buffers).

Path selection (precedence high to low):

1. `--socket <path>` (CLI; `none` disables the socket);
2. `[general] socket = <absolute path> | none` (§4.5);
3. default: `$XDG_RUNTIME_DIR/vpad/daemon.sock` when `XDG_RUNTIME_DIR`
   is set and absolute, `/run/vpad/daemon.sock` otherwise.

Any path longer than 107 characters (`AF_UNIX sun_path` limit) is a
fatal config error (config), `-ENAMETOOLONG` (runtime open/query).

Server lifecycle:

- The listener is created after the virtual pads exist and before the
  event loop registers it with epoll. Failure logs an error naming the
  path and the daemon continues: only the live view degrades, the pads
  work (§8.6 offline mode).
- Missing parent directories are created (mode 0700); the socket node is
  `chmod`-ed to 0600 (owner-only), by path, because connect() permission
  checks go through the directory entry.
- `listen()` backlog 4, nonblocking listener; one client per epoll
  wakeup, so concurrent clients are serialized (later ones wait in the
  backlog).
- Stale endpoints: when `bind()` fails with `EADDRINUSE`, a probe
  `connect()` classifies the endpoint. A live listener means another
  daemon owns the path (`-EADDRINUSE`, logged, daemon continues
  socketless). A refused connect (dead socket file) or non-socket file
  is unlinked and the bind retried once (host check, `docs/RESEARCH.md`
  §6.6: both yield `ECONNREFUSED`).
- Shutdown closes the listener and unlinks the socket file; no stray
  sockets remain after a clean SIGINT/SIGTERM stop.
- A client that stalls or disconnects mid-request can never block the
  loop: `SO_RCVTIMEO`/`SO_SNDTIMEO` of 2 s bound every read and write.

Wire format v1 (line-oriented text, LF line endings):

- One request per connection line, at most 255 characters total
  (`VPAD_IPC_REQ_MAX`). Longer requests get `error request-too-long\n`;
  unknown verbs or empty lines get `error bad-request\n`; both are
  followed by connection close. A client that disconnects before
  completing a request is answered nothing and ignored. The daemon
  survives every malformed input case. Two verbs are accepted:
  - `status` — read the live slot/binding table (below);
  - `map <absolute-device-node>` — take a *map lease* on a bound source.
- The `status` reply is a header line plus exactly one line per
  configured slot; then the server closes:

  ```text
  vpad-status 1 slots=2
  slot=1 pad="vpad Slot 1" id=045e:028e version=0114 phys="vpad/slot1" bound="Xbox Gamepad" profile="xbox360" key="vidpid:045e:028e"
  slot=2 pad="vpad Slot 2" id=045e:028e version=0115 phys="vpad/slot2" bound=none profile=none key=none
  ```

- Field order is fixed, as above. `id` and `version` are lowercase
  4-digit hex (§5.1 identity). `pad`/`phys` are the deterministic §5.1
  values; `bound`, `profile` and `key` describe the live binding:
  unquoted `none` means "slot free" (for `key`: the bound unit has no
  usable §4.4 canonical identity source).
- Quoted values escape `"` as `\"`, `\` as `\\`, and every other byte
  `< 0x20` or `>= 0x7F` as `\xNN` (lowercase hex); all other bytes are
  verbatim. Parsers must reject unknown versions, out-of-order fields,
  unknown escapes, non-sequential `slot=` numbering and trailing
  garbage.
- The whole reply fits a fixed 32768-byte buffer; if a snapshot could
  not fit, the server sends `error status-too-large\n` instead.

Map lease (`map <device-node>`), used by `vpad map` to read a
controller the daemon has grabbed (§12.2):

- The daemon looks up the source whose `path` equals the node. When one
  is bound it suspends it (`source_ops.suspend`: release `EVIOCGRAB`
  with `NULL`, stop forwarding, keep the slot binding), then replies
  `ok\n` and **keeps the connection open**. The connection *is* the
  lease: it is released when the client closes it. A `map` request with
  no map-ops support (or a bad/relative node) gets `error
  bad-request\n`; a lease failure gets `error cannot-release\n`; a
  second `map` while a lease is active gets `error busy\n` (all followed
  by close).
- While the lease is active the daemon ignores that source's readable
  events (the client is the grabber, so normally there are none). When
  the lease connection closes (normally, or on a crash/timeout), the
  daemon re-grabs the source (`source_ops.resume`, bounded `EBUSY`
  retries), drains stale events, resyncs and re-emits the current state.
- The node argument must be absolute and shorter than the 200-byte
  argument buffer. Only one lease may be active at a time. The lease is
  torn down on daemon shutdown; `ipc_server_close` closes the lease
  connection without resuming (the sources are torn down anyway).

`vpad list` behavior (§8.6): it always prints the config view and the
`/dev/input` pad scan first, then queries the socket. When reachable it
prints `daemon: reachable at '<path>' (protocol v1)` and one line per
slot with the current binding; when unreachable (missing socket file
`ENOENT`, stale/dead endpoint `ECONNREFUSED`) it prints
`daemon: not reachable at '<path>' ...` and keeps the offline view.
Pinned exit code: `vpad list` exits **0** in both cases — the offline
view is a valid answer; only usage errors (exit 2) and unreadable input
directories for `discover` (exit 1) differ.

## 5. Virtual devices

### 5.1 Identity

Each slot creates an Xbox 360-compatible uinput device:

```c
id.bustype = BUS_USB;
id.vendor  = 0x045e;
id.product = 0x028e;
id.version = 0x0114 + slot_index;
snprintf(name, "vpad Slot %zu", slot_index + 1);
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
- `EV_FF` with `FF_RUMBLE` and `FF_CONSTANT`. The kernel rejects
  uploads of unadvertised effect types with `-EINVAL` (RESEARCH §9),
  so `FF_CONSTANT` is advertised to make the bridge's constant →
  rumble translation reachable from applications.
- `ff_effects_max` set to a reasonable limit (for example 16).
- `UI_ABS_SETUP` for absinfo.
- `EV_SYN` after every batch.

Pinned: every axis gets `fuzz = 0`, `flat = 0`, `resolution = 1`
and an initial `value` of 0 (neutral); there is no kernel-side deadzone,
consumers apply their own. `ff_effects_max = 16`.

### 5.3 Lifetime

- Create all configured virtual pads at startup, in slot order.
- Keep them alive for the daemon lifetime.
- On physical disconnect, emit neutral state and keep the virtual pad.
- Do not destroy/recreate individual pads during normal operation.
- On daemon exit with the default `uinput` sink, destroy pads cleanly
  with `UI_DEV_DESTROY`. With the optional kernel sink (§5.6) the pads
  outlive the daemon: exit only detaches from them.

### 5.4 uinput implementation notes

Pinned down in the uinput implementation (`src/virtual/sink_uinput.c`, `src/binding/slot.c`,
`src/core/main.c`):

- Startup sequence: load config → create pads in slot order (slot 1
  first) → emit one full neutral state report per pad → block in an
  `epoll` loop on a `signalfd` for SIGINT/SIGTERM (blocked process-wide
  with `sigprocmask` before the fd exists) → destroy all pads in reverse
  slot order (`UI_DEV_DESTROY` + `close`). The loop registers the source
  and hotplug fds as they appear.
- Per-pad uinput creation order: open the node with
  `O_RDWR | O_NONBLOCK | O_CLOEXEC` (FF control events are delivered as
  readable events on the pad fd and the VFS rejects `read()` on an
  `O_WRONLY` fd, RESEARCH §6.3) →
  `UI_SET_EVBIT` (EV_KEY, EV_ABS, EV_FF) → `UI_SET_KEYBIT` (11 buttons)
  → `UI_SET_ABSBIT` (8 axes) → `UI_SET_FFBIT` (`FF_RUMBLE`) →
  `UI_DEV_SETUP` (name, `BUS_USB` id, `ff_effects_max = 16`) →
  `UI_ABS_SETUP` per axis → `UI_SET_PHYS` → `UI_DEV_CREATE`. Any
  failure closes the fd, logs the failing ioctl and node, and aborts
  startup.
- Partial creation failure rolls back: `slot_manager_init_backend()`
  destroys every already-created pad and leaves all slot pad pointers
  NULL before returning the error.
- "Nonzero neutral state" is implemented as one full non-empty state
  report per pad at startup: a single batch of 20 `input_event` records
  (all 11 button codes released, all 8 axis codes at center/zero) plus
  one `SYN_REPORT`, so every consumer observes an explicit baseline.
- `emit()` writes the full state, not a diff, followed by one
  `SYN_REPORT`; the batch is stack-allocated (no hot-path heap). A
  diff-based emit is a possible optimization.
- FF: `EV_FF`/`FF_RUMBLE`/`ff_effects_max` are advertised. An early
  version of the daemon never read the uinput fd, so uploaded effects
  were never consumed and an application uploading an FF effect blocked
  until the kernel's 30 s request timeout (see RESEARCH §9); pads from
  that version must not have been used with rumble enabled. The FF
  bridge (§5.5) closes this hazard.
- CLI test aids: `--once` (create pads, emit neutral, destroy, exit 0)
  and `--uinput-path <node>` (override `/dev/uinput`; lets tests inject
  open/ioctl failures deterministically).
- udev fallback: `packaging/99-vpad.rules` sets `ID_INPUT_JOYSTICK=1`
  for `ATTRS{name}=="vpad Slot *"`; installed by
  `make install` (§10.1).
- Tests locate the created `/dev/input/eventN` node by scanning
  `/dev/input` and matching `EVIOCGNAME`, because udev creates and
  removes nodes asynchronously.

### 5.5 Force feedback bridge

The bridge connects FF effects uploaded by applications on a virtual pad
to the bound physical source. Kernel-side facts are recorded in
RESEARCH §9; this section pins the implementation (`src/virtual/ff.c`,
`src/virtual/sink_uinput.c`, `src/physical/source_evdev.c`, `src/binding/slot.c`, `src/core/main.c`).

Effect id spaces:

- The **pad-side id** is reserved by the kernel on the virtual pad
  (0..`ff_effects_max - 1` = 0..15) before the upload reaches the
  daemon; `UI_BEGIN_FF_UPLOAD` delivers it in `up.effect.id`.
- The **physical id** is assigned by the source's kernel FF core via
  `EVIOCSFF` (requested with `id = -1`).
- The per-slot `struct ff_bridge` maps pad-side id → physical id. Both
  tables are fixed size; there is no heap allocation in the FF path.

Control flow (single-threaded, inside the daemon's epoll loop):

- Each slot's uinput fd is registered with epoll (`slot_ff_fd`, tag
  `EP_SLOT`). `sink_service_ff` reads up to 16 event records and answers
  every request immediately: `UI_FF_UPLOAD` → `UI_BEGIN_FF_UPLOAD` →
  bridge → always `UI_END_FF_UPLOAD`; `UI_FF_ERASE` →
  `UI_BEGIN_FF_ERASE` → bridge → always `UI_END_FF_ERASE`. An upload is
  acknowledged with retval 0 even when degraded (accepted without a
  physical effect) so the uploading application is never left waiting;
  only malformed ids out of the `ff_effects_max` range get a negative
  retval. If an `END` ioctl itself fails, the error is logged loudly:
  the uploading application stays blocked until the kernel's 30 s
  timeout.
- `EV_FF` events written by applications to the pad (play/stop, code =
  pad-side effect id) are forwarded as `ff_play` on the source.
  `FF_GAIN`/`FF_AUTOCENTER` settings are not bridged (logged at debug).
- Plays are also driven by the source's own kernel when it replays the
  uploaded effect; the daemon's forwarding covers the explicit
  write-to-evdev path.

Translation and fallback rules (`ff_translate_effect`, pure):

1. `FF_RUMBLE` passes through when the source supports it. This is the
   common case: applications rumbling through SDL upload `FF_RUMBLE`
   directly. The pads advertise `FF_RUMBLE` and `FF_CONSTANT`; the
   kernel does *not* pre-convert constant effects (RESEARCH §9), so
   they reach the daemon and are translated here.
2. Any magnitude-carrying effect degrades to `FF_RUMBLE` when the
   source supports it (0x7fff-scale peak magnitude, including envelope
   levels, scaled up to the 0xffff rumble scale; strong = weak).
3. A native representation on the source (constant → `FF_CONSTANT`,
   sine periodic → `FF_PERIODIC`/`FF_SINE`) when the source advertises
   those bits.
4. For sources without `FF_RUMBLE`: constant, then sine fallbacks.
5. `FF_RUMBLE` on a source without rumble support: scaled
   constant/sine fallback.
6. Anything else (condition effects, custom waveforms, a source with no
   usable FF bits) is accepted and discarded on the pad side so the
   application is released; the drop is logged at debug.

Condition effects (`FF_SPRING`/`FF_FRICTION`/`FF_DAMPER`/`FF_INERTIA`)
are normally rejected by the kernel before reaching the daemon (the pad
does not advertise them and ff-core has no conversion): documented
behavior, not an error.

Binding lifecycle:

- `slot_bind` attaches the bridge to the source (fresh table per
  binding); `slot_unbind`/disconnect detaches it, erasing every mapped
  physical effect through the source ops first, before the source fd is
  closed. Closing the source fd additionally makes the kernel drop any
  effect that fd owns (RESEARCH §9).
- With no bound source, uploads are still acknowledged and held
  pad-side without a physical counterpart (`n_degraded`), so plays and
  erases stay consistent until a source is bound.

### 5.6 Kernel sink implementation notes (M5, implemented)

Optional backend that keeps the virtual pads alive across daemon
restarts (`docs/PLAN.md` M5, decision `docs/RESEARCH.md` §7.3). Selected
by `[general] sink = kernel` (§4.5); `uinput` remains the default and the
module is never required for normal operation.

Components:

- `src/kernel/vpad_ctl.c` + `src/kernel/vpad_ctl_uapi.h` (built by
  `make kernel`, which stages them with a generated `Kbuild` fragment
  into `build/kernel/` and runs kbuild there, so all module artifacts
  live under `build/`; skipped non-fatally by `make test` when no
  kernel headers are installed): a small module exposing the char
  device `/dev/vpad-ctl`
  (class `vpad_ctl`, udev rule `99-vpad-ctl.rules`: GROUP=vpad
  MODE=0660). It owns only the persistent input devices (module param
  `max_devices`, default 16) and forwards events; policy, mapping and
  the FF bridge stay in userspace.
- `src/virtual/sink_kernel.{c,h}`: the userspace `sink_backend` speaking
  the module's protocol. The capability tables are byte-identical to
  `sink_uinput.c` — required for re-adoption identity matching.

ABI: fixed-size records of `VPAD_CTL_RECORD_SIZE` (440) bytes over the
control fd, shared through `src/kernel/vpad_ctl_uapi.h` with static asserts
on both sides. One `open()` is one sink session. Record types:
user→kernel `CREATE` (declare/adopt a slot's pad with its full
capability description), `DESTROY` (explicitly remove a pad), `EMIT`
(one `input_event` for a slot; the backend batches a state as
buttons + axes + `SYN_REPORT`), `FF_REPLY` (answer one queued FF
request), `QUERY` (which pad owns a slot); kernel→user
`CREATE_RESULT` (accepted/refused, `reused` flag), `FF_REQUEST`
(upload/erase/play from an application on the pad) and `QUERY_RESULT`
(identity plus a stable `birth_ms` creation timestamp). The daemon
never uses `QUERY`; the test tool `vpad-sink-ctl` (§14) does, because
pads registered by bare `input_register_device` have no parent device
and therefore no `/sys device/uevent` node — `QUERY` is the only
handle on a pad no daemon currently owns (§12).

Semantics:

- Persistence: neither daemon exit nor `sink_destroy` removes a pad —
  destroy only detaches (logged as "stays alive"); only an explicit
  `DESTROY` record or module unload removes pads.
- Re-adoption: `CREATE` with an identity (name/vendor/product/version)
  and capability set exactly matching a held pad adopts it
  (`CREATE_RESULT.reused = 1`, logged as "re-adopted"); any mismatch is
  refused with `-EEXIST` and the daemon falls back to uinput with a
  logged error for the whole run. The most recent `CREATE` of a slot
  owns its FF routing.
- FF: `FF_REQUEST`s are queued per-file and never block the kernel; the
  daemon drains them from the event loop (`sink_service_ff`, polled,
  dispatched to the §5.5 bridge, answered with `FF_REPLY`). Requests
  for a slot with no attached owner are dropped.
- The control fd is registered in the daemon's epoll; `O_NONBLOCK` at
  `open()` is therefore mandatory (the module's `poll()` must also only
  report `EPOLLIN` when its queue is non-empty — an always-ready poll on
  a blocking fd deadlocks the single-threaded event loop in the kernel's
  read wait, host-verified failure 2026-11-28).
- `create` performs the `CREATE`/`CREATE_RESULT` handshake bounded by a
  5 s poll timeout; a wedged or hung-up module can never hang the
  daemon. EMIT write failures (`-EPIPE` when the module vanishes) are
  logged; SIGPIPE is ignored by the daemon so a vanished pad node cannot
  kill it (§5.4).
- Backend selection in `run_daemon`: `sink = kernel` opens `sink_path`
  (default `/dev/vpad-ctl`); on any failure the daemon logs an error
  naming the node and falls back to the uinput backend. `vpad doctor`
  reports a missing/inaccessible node as a problem only when
  `sink = kernel` (§12.4).

Tests: the backend is unit-tested end to end over a socketpair seam
(`sink_kernel_create_on_fd`, no module or root needed) covering the
handshake, refused `-EEXIST`, batch contents, `-EPIPE` on a dead node
and the FF upload round trip; the runtime persistence/re-adopt/FF tests
in `tests/run_cli_tests.sh` skip unless `/dev/vpad-ctl` is accessible.

## 6. Slot and binding policy

### 6.1 First-free policy (initial)

- On source added, choose the lowest slot with no bound source (an
  explicit `[device] slot =` pin still wins first, §6.2).
- If no free slot, log a warning and ignore the source.
- On source removed, clear the binding but keep the virtual pad.
- On reconnect, the controller gets the lowest free slot.

Pinned in the binding implementation (`src/binding/slot.c`, `src/binding/policy.c`):

- Slot index bases: the `slot_*` API (`slot_bind`, `slot_unbind`,
  `slot_emit_state`, `slot_first_free`) uses 1-based indices matching the
  `[slotN]` config numbering; `policy_ops.select_slot` and
  `on_source_added` return 0-based indices for array access. The
  conversion happens once inside the first-free policy.
- `slot_bind` fails with `-EBUSY` on an already-bound slot; `slot_unbind`
  fails with `-ENOENT` on a free slot and emits the neutral state to the
  pad on success.
- The policy only selects and binds; emitting forwarded states is the
  daemon's job (`slot_emit_state`).

### 6.2 Additional policies (M5, implemented)

Implemented in `src/binding/policy.c` on the same `policy_ops` interface:

- `sticky`: remember identity → slot and reclaim it on reconnect.
- `fixed`: `.ini` pins identity → slot via the `[device "..."]` `slot =`
  key; units without a pin fall back to first-free so a partially pinned
  config still works.

Pinned in the binding implementation:

- Pin precedence: an explicit `slot =` pin from the best-matching device
  section (§4.4 identity precedence) wins under **every** policy
  (`first-free`, `sticky` and `fixed`); un-pinned units follow the
  policy's own rule. The policy consults the live identity through
  `policy_ctx` (built by the daemon from the evdev probe).
- Pin conflicts: when the pinned slot is occupied by another unit, the
  late arrival is warned about and ignored (`select_slot` reports
  `-EBUSY`); the incumbent keeps the slot. A pin above `slots` warns at
  daemon start and is ignored.
- Sticky memory is runtime-only: the `canonical key → slot` table lives
  in the policy instance (fixed size `VPAD_MAX_SLOTS * 4`, LRU
  eviction), is recorded at bind time, survives disconnect/reconnect,
  and is lost on daemon restart. A remembered slot that is occupied
  falls back to first-free with a warning. Units with no canonical key
  (§4.4, `-ENODATA`) behave as first-free and are not remembered.
- Per-slot `[slotN] bind =` is parsed but not effective: `auto_bind`
  selects the policy for all slots; setting a non-default per-slot bind
  warns. A `promote` policy (a newly connected controller becomes
  Slot 1) is not scheduled. All policies implement the same
  `policy_ops` interface.

## 7. Force feedback

Implemented; the pinned behavior is §5.5. Requirements:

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
  - the daemon's own `vpad Slot *` devices;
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

### 8.5 Source and hotplug implementation notes

Pinned down in the source/hotplug implementation (`src/physical/source_evdev.c`,
`src/physical/hotplug.c`,
`src/physical/mapping.c`, `src/core/main.c`):

- Candidate classification is capability-bitmap based, independent of udev:
  a device qualifies when it has `EV_KEY` and any gamepad button code in
  `BTN_JOYSTICK..BTN_THUMBR` (0x120..0x13c), or as a fallback `ABS_X` +
  `ABS_Y` plus one of `BTN_SELECT`/`BTN_START`/`BTN_MODE`. Skip rules:
  name prefix `vpad Slot ` (own pads) and vendor:product `28de:11ff`
  (Steam virtual pad).
- `EVIOCGRAB` failure behavior is `[general] grab_failed`:
  `skip` (default) closes the fd and reports the error; `continue` keeps
  reading without exclusive access. Both log a warning naming the device.
- `EVIOCSCLOCKID(CLOCK_MONOTONIC)` is best-effort: failure is a debug
  record, not fatal (older kernels, fake fds).
- Reads are batched: one `read()` per epoll wakeup over a fixed
  64-`input_event` buffer, no heap in the hot path. Partial trailing
  records are logged and ignored. `read()` returning 0 means the device
  disappeared: `-ENODEV`.
- `SYN_DROPPED`: events up to the next `SYN_REPORT` are discarded; the
  authoritative state is rebuilt with `EVIOCGKEY` (buttons) and
  `EVIOCGABS` (each mapped axis code). If those ioctls fail, the last
  known state is kept and a warning is logged.
- The forwarder emits one full virtual-pad state report per completed
  input batch, but only when the mapped state actually changed since the
  last emit (`memcmp` against the per-source last-emitted state).
- The mapping lookup key is `(ev_type, code)`, not the code alone: evdev
  code spaces overlap (`ABS_*` vs `KEY_*`). `mapping_apply` therefore
  takes the event type explicitly. The built-in default profile is the
  identity mapping of standard Xbox-like codes with clamping;
  `mapping_profile_load` loads declared `[profile:...]` sections and the
  built-ins (§8.6).
- Hotplug backend: a udev monitor (input subsystem filter) when vpad is
  built with libudev (`VPAD_HAVE_UDEV`, set by the Makefile via
  pkg-config); otherwise an inotify watch of `/dev/input`
  (`IN_CREATE|IN_DELETE|IN_MOVED_TO|IN_MOVED_FROM`, filtered to
  `event*` names). Both decode to add/remove events for
  `/dev/input/event*` nodes; the inotify path is the always-available
  fallback and is exercised directly by the unit tests.
- The daemon keeps a fixed table of 16 `source_evdev` slots (no heap in
  the event hot path) and a single epoll: signalfd (SIGINT/SIGTERM),
  the hotplug monitor and one fd per open source. A startup scan of
  `/dev/input` covers devices present before start; hotplug add/remove
  keeps the table current. `EPOLLHUP`/`EPOLLERR` or `-ENODEV` release
  the slot with a neutral emit.
- Opening a candidate node retries briefly on `EACCES` only (4 attempts,
  100 ms apart): the kernel creates the node with default permissions
  and udev applies group/mode asynchronously afterwards (RESEARCH
  §6.2), so an inaccessible node right after its add event is normally
  transient; this is what makes freshly created uinput nodes (the
  daemon's own pads, test fake sources) reliably openable. Other
  `open()` errors are not retried in place; a permanent `EACCES` gets
  a loud "giving up after N retries" warning and the daemon keeps
  running. Attach handling is not the event hot path, so the bounded
  sleep is acceptable.

### 8.6 Mapping profile implementation notes

Pinned down in the profile implementation (`src/virtual/identity.c`, `src/config/config.c`,
`src/physical/mapping.c`, `src/physical/source_evdev.c`, `src/core/main.c`):

- Profile selection order for one physical unit
  (`mapping_select_profile()`), evaluated after the binding policy has
  picked the slot (the slot's `profile =` reference is what `auto` or an
  explicit name applies to):

  1. a `[device "..."]` section that matches the unit and declares
     `profile =` wins over everything;
  2. slot reference `auto`: the first declared profile (file order) with
     at least one `match` token that hits the unit;
  3. otherwise — no configured profile matched — the built-in `generic`
     profile is used. This is the documented fallback and is *not* an
     error; it is logged with the reason.
  4. an explicit slot profile that fails to load logs a warning and also
     falls back to `generic`.

  The chosen profile and the decision reason are logged at bind time
  (`bound to slot N (profile 'X': reason)`).
- Scratch profiles live in a fixed per-source-index table in the daemon
  context (`profile_scratch[16]`); built-ins are static const. No heap
  allocation, no string work in `mapping_apply`.
- `mapping_apply` applies every entry matching `(type, code)`; hat rows
  with polarity set the hat axis to their polarity while pressed and
  clear it only when it currently equals their own polarity, so
  up/down/left/right button pairs compose correctly on one hat axis.
- Built-in profiles: `default` (the Xbox-like identity table) and
  `generic` (that table plus `BTN_DPAD_*` digital d-pad rows and
  `BTN_TL2`/`BTN_TR2` digital trigger rows). `generic` is a superset
  table: rows for codes a device never reports simply never fire, and
  missing controls stay neutral.
- `vpad discover [--config F] [--input-dir DIR]` probes every
  `event*` node in `DIR` (default `/dev/input`) read-only
  (`O_RDONLY`; only `EVIOCG*`/`EVIOCGBIT` ioctls are used, never
  `EVIOCGRAB`) and prints name, bus/vendor/product/version, phys, uniq,
  the canonical identity key (§4.4), the matching `[device]` section if
  any, candidate status with the exclusion reason, and the profile the
  daemon would select (using the first slot's reference as the
  representative). Non-evdev nodes are reported and skipped; exit `0`,
  except `1` when the directory itself cannot be opened.
- `vpad list [--config F] [--input-dir DIR] [--socket PATH]` prints the
  effective config (as `--check-config`) plus a scan for live vpad pads:
  nodes whose name starts with `vpad Slot ` and whose `EVIOCGID`
  version is `0x0114 + (slot-1)` (§5.1). It then queries the daemon's
  query socket (§4.6): when reachable it prints the live
  source-to-slot bindings (pad identity, bound unit name, canonical key
  and active profile per slot); when not reachable it prints a clear
  `daemon: not reachable at '<path>'` note and keeps the offline view.
  Exit code stays 0 either way (§4.6).
- `vpad attach <device-key> --profile <name> [--config F] [--input-dir
  DIR] [--yes]` (M5) attaches an existing profile to a controller:
  it validates the key (§4.4 grammar) and the profile name (must be a
  declared `[profile:...]` section; `auto` and the built-ins are not
  attachable), requires at least one *connected candidate* device to
  match the key (same classification as the daemon), then merges a
  `[device "<key>"]` section with `profile = <name>` into the user
  config using the config editor: an existing section's other keys (for
  example `slot =`) are preserved. Write target: `--config` path, else
  the loaded user file, else the first writable §4.1 candidate; `/etc`
  is always refused. An existing section is not overwritten without
  confirmation (prompt on stdin, or `--yes`). Exit `0` on success, `1`
  on unknown profile / no matching controller / refusal / I/O error,
  `2` on usage.
- `vpad map [device-key] [--profile <name>] [--config F] [--input-dir
  DIR] [--timeout <s>] [--yes]` (M5) creates a profile interactively
  from a connected controller and attaches it. Target selection: the
  given key, else the only connected candidate (0 or multiple candidates
  fail with a clear listing). The profile name defaults to
  `custom-<vid><pid>`. The node is grabbed (`EVIOCGRAB`); when that fails
  with `EBUSY` and the query socket is reachable, `map` takes a map lease
  on the device (`map <node>`, §4.6) so a running daemon releases its own
  grab, then retries the grab. An `EBUSY` that persists (a foreign
  holder such as Steam Input, or `--socket none`) is a clear error — the
  wizard would receive no events otherwise (the kernel delivers evdev
  events only to the grabbing client); other grab errors stay a note.
  The wizard then walks all 23 virtual controls in
  config-key order: for each it prompts, waits up to `--timeout` seconds
  (default 10) for a press on the device (`EV_KEY` value 1 or `EV_ABS`
  value != 0) or a stdin command (`src/cli/keyinput.c`):
  `n` = skip, `q` = cancel, `b` = roll back to the
  previous control — it is re-prompted with its recorded or skipped state
  discarded; at the first control the re-prompt happens without changing
  anything. When stdin is a terminal, commands are single keypresses
  (`n`/`b`/`q`, case-insensitive) read in cbreak mode without echo: no
  Enter is needed and the key never appears in the output; any other
  byte is ignored so a stray keypress cannot silently skip a control.
  The terminal is restored on every exit path and by SIGINT/SIGTERM/
  SIGHUP handlers installed for the session. When stdin is not a
  terminal (piped/scripted sessions) the classic word-per-line protocol
  stays available (`n`, `s`, `q`/`cancel`, `b`/`back`, anything else
  skips). The device fd is opened `O_NONBLOCK` and the poll loop polls
  device and stdin together: benign queued events (a release, an `EV_ABS`
  returning to 0, `EV_SYN`) are drained by `wizard_wait_press`, which
  returns `-EAGAIN` so the loop re-polls instead of blocking in `read()`
  with stdin unpolled (that blocking once muted `n`/`b`/`q`). The press is recorded as the full `(ev_type, code, polarity)`
  triple: for an `EV_ABS` source the `polarity` is the sign of the
  triggering value (`-1`/`+1`), for `EV_KEY` it is 0. This lets a
  hat-based D-pad map correctly, where up/down share `ABS_HAT0Y` and
  left/right share `ABS_HAT0X` and only the value sign distinguishes the
  directions. Collisions are the same `(ev_type, code, polarity)` triple
  the config cross-check uses (so opposite directions of one axis are
  distinct), the canonical symbolic evdev name is recorded, and its
  display names the direction (`ABS_HAT0Y:-1`). A control that the config
  grammar cannot accept is rejected and re-prompted: a hat axis with the
  wrong direction sign, or an axis-sourced button without a sign, prints
  a distinct message. On completion it writes `[profile:<name>]` (a
  `match = <canonical key>` line plus one `key = CODE[:±1]` line per
  recorded control — the polarity token only where the grammar takes one,
  i.e. an axis-sourced hat or plain button) and the
  `[device "<canonical key>"]` attach through the same editor and the
  same target/overwrite rules as `attach`. Cancel or timeout write
  nothing. On every exit path the device fd is closed *before* the lease
  connection, so the daemon's re-grab never races a still-held
  `EVIOCGRAB`. Exit `0`/`1`/`2` as for `attach`. The wizard state machine
  is unit-testable without hardware (fd seam over a pipe; the stdin
  command seam over a pty built with `posix_openpt`, skipped when no
  pty is available).
- The config editor (`src/config/edit.c`) is pure text transformation:
  it preserves comments and unrelated sections, normalizes the trailing
  newline, and reports whether the target section already existed so
  the CLI can ask before overwriting. A `--config` file that does not
  exist yet is accepted for `attach`/`map` only (it is the file to
  create); every other invocation still fails on a missing explicit
  config.
- Positional subcommands are mutually exclusive and combined with the
  global config options; unknown or duplicated subcommands exit `2`.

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

### 10.1 udev and the vpad group

`packaging/99-vpad.rules` (installed by `make install` as
`$(UDEV_RULES_DIR)/99-vpad.rules`, default `/etc/udev/rules.d/`; the
distro packaging overrides `UDEV_RULES_DIR` to
`/usr/lib/udev/rules.d`) ships two rules:

```udev
KERNEL=="uinput", GROUP="vpad", MODE="0660"
SUBSYSTEM=="input", ATTRS{name}=="vpad Slot *", ENV{ID_INPUT_JOYSTICK}="1"
```

- The first grants the `vpad` group read-write access to `/dev/uinput`
  (the daemon opens it `O_RDWR`, §5.4). The group itself is created by
  `packaging/vpad.sysusers` (installed as
  `$(SYSUSERS_DIR)/vpad.conf`, default `/etc/sysusers.d/`, packaging
  overrides to `/usr/lib/sysusers.d/`; consumed by
  `systemd-sysusers`: `g vpad - -`); daemon users must be added to it.
- The second is the classification fallback so SDL (which enumerates
  through udev) always sees the pads as joysticks.
- Event nodes stay owned by the standard `input` group: the daemon user
  must also be a member of `input`. No rule changes `/dev/input/*`
  permissions.
- `/dev/uinput` is never made world-writable.

`packaging/99-vpad-ctl.rules` (installed next to the other rule) grants
the same group access to the optional kernel sink's control node
(§5.6):

```udev
KERNEL=="vpad-ctl", SUBSYSTEM="vpad_ctl", GROUP="vpad", MODE="0660"
```

It only matters when `sink = kernel`; with the default backend the node
does not exist and the rule matches nothing. The rule ships in the
userspace `vpad` package (harmless without the module); the module itself
ships separately as `vpad-dkms` / `akmod-vpad` (§10.4).

A host `make install` (empty `DESTDIR`) runs `systemd-sysusers` for the
shipped fragment, runs the group-setup helper below, reloads the udev
rules and retriggers both the input
subsystem and the `/dev/uinput` node itself (`udevadm trigger
--sysname-match=uinput`: uinput is a `misc`-subsystem device, so an
input-only trigger never re-applies its group/`0660` rule to the
existing node); staged installs (package builds) skip all of it so
they never touch the build host. After any manual rule change:
`udevadm control --reload-rules && udevadm trigger` and re-plug pads.
Group membership added with `usermod` applies at the next login;
`sg <group> -c '...'` / `newgrp <group>` activate it in the current
session, but the systemd user manager keeps the login-time group list
(`daemon-reexec` does not refresh it), so the user service needs a
fresh login.

`packaging/vpad-group-setup.sh` (installed as
`$(PREFIX)/lib/vpad/vpad-group-setup.sh`) automates the membership step
everywhere a package or a host install runs with privilege. It is
called by `make install` (empty `DESTDIR`), the `.deb` `postinst`, the
RPM `%post` and the Arch `vpad.install` pacman hook, right after the
sysusers fragment is applied. Target users: `$SUDO_USER` when it names
a non-root account; otherwise every human user (UID >= 1000 with a
login-capable shell, minus `nobody`) — RPM and pacman run their scripts
with a scrubbed environment, so the fallback is what makes them work.
Membership is added with `usermod -aG vpad` only for users who are not
members yet (idempotent), and the helper creates the group itself with
`groupadd` if sysusers has not been applied yet (Arch). It deliberately
does **not** touch the `input` group: blanket membership would grant
every human user raw keyboard access, and a user-session daemon gets
the physical pads through logind seat ACLs; the optional `input` step
stays documented. The helper never fails a package transaction: every
error is a warning on stderr and the exit status stays `0`. It honors
two test hooks, `VPAD_PASSWD_FILE` and `VPAD_GROUP_SETUP_DRY_RUN=1`,
used by the CLI test suite (faked `usermod`/`getent`/`groupadd` on
`PATH`; no test touches the real group database).

### 10.2 systemd

`packaging/vpad.service` (installed as
`$(PREFIX)/lib/systemd/user/vpad.service`) is a **user** service:

- `Type=simple`, `ExecStart=/usr/local/bin/vpad` (the default `make
  install PREFIX`);
- `Restart=always`, `RestartSec=2`;
- `After=graphical-session.target`, `PartOf=graphical-session.target`,
  `WantedBy=default.target`;
- `NoNewPrivileges=yes` (compatible with group-based device access: the
  groups come from the account, not from file capabilities).

Enable with `systemctl --user enable --now vpad.service`. A system
service variant (reading `/etc/vpad/vpad.ini` and running as a dedicated
user in the `vpad`/`input` groups) is future work.

`make install DESTDIR=… [PREFIX=…]` stages binary, example config, udev
rule, user unit, sysusers file and group-setup helper (§10.1);
`make uninstall` removes exactly
those paths (covered by the CLI test suite round trip).

### 10.3 Distro packages and release pipeline

The release version is single-sourced from the root `VERSION` file. The
Makefile reads it (`VERSION ?=`, overridable via command line or
environment) and injects `-DVPAD_VERSION="…"` into every translation
unit, so `vpad --version` and the package metadata always agree.

Packaging scripts (all POSIX `sh`, artifacts land in `build/dist/`, directory
overridable with `VPAD_OUT_DIR`; exit codes `0` / `2` invalid version /
`3` missing tooling):

- `packaging/build-dist.sh VERSION` — source tarball
  `build/dist/vpad-<VERSION>.tar.gz` (top dir `vpad-<VERSION>/`, only tracked
  sources).
- `packaging/build-deb.sh VERSION` — `make install DESTDIR=…
  PREFIX=/usr` into a staging tree, then `dpkg-deb --build` (fallback:
  manual `debian-binary` + `control.tar.gz` + `data.tar.gz` via `ar`).
  `postinst` runs `systemd-sysusers`, calls the group-setup helper
  (§10.1), reloads the udev rules and
  retriggers the input subsystem plus the `/dev/uinput` node; the MIT
  `LICENSE` ships as `/usr/share/doc/vpad/copyright`. Inspecting the
  built `.deb` uses `dpkg-deb -c` (lines prefixed with mode/owner) or
  the uncompressed `dpkg-deb --fsys-tarfile` stream.
- `packaging/build-rpm.sh VERSION` — runs `rpmbuild -bb
  packaging/vpad.spec` against the dist tarball. `vpad.spec` defaults
  to `License: MIT` (overridable via `vpad_license`), requires
  `systemd-devel` so the udev hotplug backend is compiled in, and
  disables debug subpackages (`%global debug_package %{nil}`) unless
  `rpmbuild --with debuginfo` is given: the `find-debuginfo` brp hook
  is a Red Hat toolchain (needs `eu-strip`) and its absence breaks
  `%install` on other rpm hosts. RPM `Version` may not contain `-`,
  so the version's first `-` suffix is mapped to `~` for RPM while
  the tarball keeps the original name; `VPAD_RPM_NODEPS=1` skips
  build-dependency checks (used by the gated tests on bare hosts).
- `packaging/build-arch.sh VERSION` — builds the source tarball via
  `build-dist.sh`, stages `packaging/arch/*/PKGBUILD.in` into scratch
  directories with the version, the tarball checksum and the original
  release string substituted, and runs `makepkg`. Arch `pkgver` may not
  contain `-`, so a `-` suffix is stripped for the package version while
  the tarball is repacked under the sanitized name (the RPM `-`→`~` idea,
  adapted so makepkg's extraction directory matches). The packages
  install the daemon under `/usr` with the same layout fixes as the
  `.deb`/`.rpm`; the Arch daemon package ships a `vpad.install` pacman
  hook that calls the group-setup helper (§10.1) after install and
  upgrade; `VPAD_ARCH_NODEPS=1` adds `makepkg --nodeps` (used by
  the gated tests). `makepkg` refuses to run as root, so the builder must
  run as a normal user (the release job creates one).

All packages install under `/usr` (unlike the `make install` default
`/usr/local`): the example config is relocated from `$(PREFIX)/etc` to
`/etc/vpad` and the shipped user unit's `ExecStart` is rewritten to
`/usr/bin/vpad`. Package builds use dedicated build directories
(`BUILD ?= build`, e.g. `build/pkg-deb`) so they never clobber the
developer tree with a different `-DVPAD_VERSION`.

Release pipeline (`.github/workflows/release.yml`, GitHub Actions):
triggered **manually** (`workflow_dispatch`) with a `version` input;
validates the version format, refuses an existing `v<version>` tag,
runs `make test WERROR=1`, builds the `.deb` (ubuntu runner), the
`.rpm` and source tarball (fedora container) and the Arch packages
(`archlinux` container, built as a non-root user), then creates and
pushes the annotated tag `v<version>` and publishes a GitHub Release
with the artifacts attached. Packaging scripts are covered by the CLI
test suite: invalid-version rejections always run, successful package
builds run when `dpkg-deb`/`ar`/`rpmbuild`/`makepkg` are available and
skip otherwise. The `packaging/arch/` PKGBUILDs are written to be
copy-to-AUR ready (a valid checksum for the release tarball and an
`updpkgsums`-compatible layout); publishing to the AUR is a manual,
out-of-repo step.

### 10.4 Kernel module packages (DKMS / akmods)

The optional kernel sink module (§5.6) is **not** a compiled artifact in
any package: an out-of-tree `.ko` is tied to one kernel ABI and would not
load on a user's kernel. Instead, separate source-based packages build it
against the target kernel at install time:

- Debian/Ubuntu: `vpad-dkms` (`packaging/build-kmod-deb.sh`) is an
  `Architecture: all` `.deb` that ships the module sources under
  `/usr/src/vpad-<version>/` together with a kbuild `Makefile` and a
  `dkms.conf`; `Depends: dkms, make, gcc`, `Recommends: linux-headers…`.
  `postinst` registers and builds with DKMS (`dkms add` / `dkms install`,
  non-fatal when headers are absent — the DKMS kernel-install hook
  rebuilds later); `prerm` runs `dkms remove --all`.
- Fedora/RHEL: `packaging/vpad-kmod.spec` follows the RPMFusion
  akmods/kmodtool convention and produces `akmod-vpad` (ships the
  source RPM under `/usr/src/akmods/`) plus the `kmod-vpad` metapackage;
  akmods rebuilds the module for each kernel and produces
  `kmod-vpad-<kernel>`. A small `vpad-kmod-common` subpackage satisfies
  the virtual `<kmod>-common` dependency kmodtool emits.
- Arch: `packaging/arch/vpad-dkms/PKGBUILD.in` (built by
  `build-arch.sh`) ships the same staged source tree under
  `/usr/src/vpad-<version>/` (`depends: dkms`); a pacman `.install`
  scriptlet runs `dkms add`/`dkms install` on `post_install`/
  `post_upgrade` and `dkms remove --all` on `pre_remove`.

`packaging/stage-kmod.sh <version> <outdir>` is the shared stager: it
copies `vpad_ctl.c` + `vpad_ctl_uapi.h` and writes the kbuild `Makefile`
(with `-DVPAD_MODULE_VERSION`) and `dkms.conf`. Both package builders use
it, so the module source tree is identical everywhere and the top-level
Makefile is not needed. `build-rpm.sh` substitutes the
`@VPAD_VERSION@`/`@VPAD_DIST_VERSION@` placeholders into a staged copy of
`vpad-kmod.spec` so the source RPM akmods later rebuilds carries the same
version; without `kmodtool` it warns and skips the kernel package. Both
builders are invoked by `make package`.

The userspace `vpad` package `Recommends: vpad-dkms` (deb) /
`Recommends: akmod-vpad` (rpm) / `optdepends: vpad-dkms` (Arch) but never
requires them: uinput is the default sink and the daemon falls back to it
with a logged error when the module is absent (§5.3). Loading the module
is `sudo modprobe vpad_ctl`.

## 11. Steam integration

vpad does not implement a Steam backend. It exposes standard Xbox 360 evdev
pads, which Steam and Proton already consume.

Operational requirements:

- Ignore Steam virtual pads (`28de:11ff`) when enumerating sources.
- `vpad doctor` (§12.4) detects Steam virtual
  pads and prints guidance.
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
- INI parsing, defaults, unknown keys, invalid values, line numbers
  (including the `grab_failed` key, the `sink`/`sink_path` keys with
  their helpers and the `--check-config` `sink =` line, and the
  `[profile:...]` body validation: control names, symbolic evdev codes,
  lists, `none`, hat polarity rules, per-axis/per-trigger options,
  duplicate-code and range errors, built-in shadowing);
- mapping of buttons, axes, hats (raw and polarity-composed), analog and
  digital triggers, inverted axes, min/max remapping, deadzones,
  multi-code controls and the built-in `default`/`generic` profiles;
- composite identity parsing, glob matching, per-scheme matching and
  canonical key precedence (including the `serial:` udev-only rule);
- profile selection: `auto` match order, generic fallback, explicit
  references and the `[device]`-section override;
- first-free policy selection, no-free-slot, disconnect/reconnect;
- neutral state generation;
- FF bridge: pure `ff_translate_effect` fallback rules (rumble
  passthrough, constant/periodic→rumble scaling, rumble→constant/sine
  degradation, condition-effect drop, NULL arguments), attach/detach
  lifecycle with physical-erase bookkeeping, no-source accept-and-discard,
  backend-failure degradation, bad-id rejection, erase of known/unknown
  ids, re-upload replacement and play/stop forwarding — all over a fake
  recording source (no syscalls), plus a fork-based real-uinput
  upload/erase round trip gated with exit 77;
- sink backends: dispatcher contract and uinput error paths (missing
  node, non-uinput node), and the kernel sink (§5.6) driven end to end
  over a socketpair seam standing in for `vpad_ctl`
  (`sink_kernel_create_on_fd`): CREATE record contents, CREATE_RESULT
  reuse/refusal (`-EEXIST`), state batch layout (buttons + axes +
  `SYN_REPORT`, slot tagging), destroy sends no DESTROY (persistence),
  `-EPIPE` on a dead node, and the FF upload request/reply round trip
  through the real FF bridge — no module or root needed;
- evdev candidate classification over in-memory capability bitmaps;
- hotplug inotify backend over a temp directory (forced backend seam);
- evdev batch decoding, `SYN_DROPPED` resync, truncated records and
  disappearing sources through a deterministic fake fd (a non-blocking
  pipe adopted with `source_evdev_init_fd`), including reading through
  a config-loaded custom profile (`source_evdev_set_profile`);
- query-socket protocol v1 (§4.6): request validation, status
  format/parse round-trips with escaping, malformed/oversized reply
  rejection, and full server/client tests over AF_UNIX in a temp dir
  (0600 socket mode, sequential clients, stale socket reclamation,
  live-listener conflict, malformed/oversized/truncated requests,
  mid-request disconnects, path-length limits);
- config editor (§8): append to empty/preserved content, in-place
  `profile =` replacement keeping other keys, missing-key insertion,
  no-overwrite mode, exact-key section matching, trailing-newline
  normalization, invalid names/keys/body lines, small-destination
  `-ERANGE`;
- map wizard (§8): control order, skip walk, record+render (mid-walk
  unvisited controls are not rendered), `(ev_type, code, polarity)`
  duplicate `-EEXIST` rejection (opposite directions of one axis are
  distinct; same code+polarity collides), skipped controls hold no code,
  rollback re-prompts the previous control and discards its old press
  (including a recorded axis polarity), rollback clears a skipped
  flag, rollback at the first control leaves it current, two rollbacks in
  a row undo two recorded controls and clear two skips (both re-record
  cleanly), unnamed codes rejected, and `wizard_wait_press` over a pipe
  (captures the `EV_ABS` value sign as polarity, ignores
  releases/SYN/neutral, reports EOF as `-EIO`, never hangs; on a
  non-blocking fd a queue of only benign events returns `-EAGAIN`
  without blocking and a press queued afterwards is picked up by the
  next drain). Hat D-pad:
  both directions of one axis record and render `ABS_HAT0Y:-1`/`:1`
  (and `ABS_HAT0X` for left/right), a `BTN_DPAD_*` axis control renders
  with no token, a wrong-direction axis press is rejected `-EINVAL`, and
  an axis-sourced plain button needs an explicit `±1`.
- stdin command seam (§8, `vpad map`): over a pty (`posix_openpt`,
  skipped when unavailable) single keypresses act without Enter, unknown
  bytes and Enter alone are ignored, cbreak-without-echo is active while
  the session runs and the terminal is restored afterwards; over a pipe
  the word-per-line protocol still maps `back`/`q`/anything and reports
  EOF as `-EIO`; `cli_keys_end` is idempotent.

### 12.2 Integration tests

Require `/dev/input`-class access and may be skipped when unavailable:

- create one virtual pad, verify capabilities and identity via evdev ioctls;
- create multiple pads, verify unique names/versions/GUIDs;
- verify SDL sees the pad as a gamepad with the Xbox 360 mapping, using
  `vpad-sdl3-probe`;
- verify forwarded input and the neutral state on source disconnect with
  `vpad-sdl3-probe watch --json`;
- verify daemon clean shutdown destroys devices.

The first, second (via `--once` with `slots = 2`) and last items
are automated: `tests/test_sink.c` (identity, capability bitmaps,
absinfo, event read-back, `UI_DEV_DESTROY` → `ENODEV`),
`tests/test_slot.c` (slot order and rollback through a deterministic
fake backend, plus a real-uinput variant) and the CLI suite (creation
order logs, SIGTERM shutdown, uinput error paths). The SDL3 probe item
runs through `run_probe_tests.sh` against a live daemon. All hardware-
dependent tests exit `77` (skip) when `/dev/uinput` or SDL3 is
unavailable.

The forwarding and disconnect items are automated too, using
`tests/tools/vpad-fake-source.c`: a headless uinput producer (no SDL)
that creates a joystick-class device ("vpad FakeSource ..."), presses and
releases controls on a schedule and destroys the device again. The CLI
suite (gated on a writable `/dev/uinput` plus the tool) verifies
hotplug-add → classification → first-free bind, disconnect → slot
release with neutral emit, that the daemon never binds its own
`vpad Slot *` pads, and both `grab_failed` behaviors by running two
daemons against one grabbed fake source. The probe suite adds a
daemon↔probe test: the fake source drives the virtual pad and
`watch --name "vpad Slot 1" --expect-changes N` asserts SDL sees the
forwarded button/axis changes.

The CLI suite also covers the read-only subcommands without any
hardware (`discover`/`list` over a junk input directory and a missing
one, subcommand usage errors, query-socket config keys and the offline
"daemon: not reachable" view) and, in the gated block, the full profile
pipeline: a config with a `match`ing profile and a `[device]` override
shows `bound to slot 1 (profile 'X': device section override)` in the
daemon log, an unmatched device falls back to built-in `generic`, and
`discover`/`list` against `/dev/input` report the live fake source's
identity key and chosen profile and the daemon's live `vpad Slot 1`
pad respectively. The gated block also covers the query socket: the
daemon reclaims a stale socket file placed at its `--socket` path,
`vpad list --socket` prints the live binding table over the running
daemon's socket, and a clean SIGTERM shutdown leaves no socket file
behind.

The gated block also covers the write-side CLI (§8): `vpad attach`
against a live fake source merges the `[device]` section into the
config, the freshly written config both parses (`--check-config`) and
applies (the daemon logs the device-section profile override for the
fake source), re-running attach without confirmation refuses and leaves
the file, and `--yes` overwrites. `vpad map` runs the full wizard
against a fake source started with `--press-seq` (one press per second
in wizard control order): the written config contains the
`[profile:...]` section with the expected symbolic codes (`a =
BTN_SOUTH` ... `rt_button = BTN_TR2`), parses, and carries the attach;
`q` on stdin cancels without writing, and a controller that never
presses aborts after `--timeout` seconds without writing. A second
wizard run against a `--press-seq --press-hat` source (hat D-pad: the
same `ABS_HAT0Y`/`ABS_HAT0X` code with opposite value signs) writes
`dpad_up = ABS_HAT0Y:-1`, `dpad_down = ABS_HAT0Y:1`,
`dpad_left = ABS_HAT0X:-1` and `dpad_right = ABS_HAT0X:1`, logs no
"already mapped" collision, and the result parses. The attach/map
error paths (missing key/profile, invalid key/profile name, unknown
profile, no matching or no connected controller, bad `--timeout`) are
covered without any hardware.

The CLI suite also covers `vpad doctor` deterministically
without hardware (pinned exit codes: a `/dev/null` stand-in uinput node
plus an empty input directory → 0; a missing uinput node or unopenable
input directory → 1; usage → 2), the packaging files' content, and the
`make install DESTDIR=…` / `make uninstall` round trip. In the gated
block the FF bridge is tested end to end: the fake source runs with
`--ff` (advertising `FF_RUMBLE`, servicing its own uploads), the
`--send-ff` client uploads rumble/constant/condition effects on the
daemon's pad (the condition effect must be rejected in the kernel),
plays and erases; the fake source's log must show exactly the two
representable uploads arriving as `FF_RUMBLE` plus the forwarded play.
The probe suite's gated rumble test drives SDL `rumble` on the virtual pad
and asserts it reaches the physical source through the bridge.

The kernel sink (§5.6) is covered at three levels. The backend protocol
is unit-tested over the socketpair seam (12.1). The CLI suite tests
`sink`/`sink_path` parsing (`--check-config` errors and the reported
`sink =` line) without hardware, the `vpad-sink-ctl` tool's usage and
I/O error paths, and in the uinput-gated block that `sink = kernel`
with an unusable node logs the fallback and still runs on uinput. The
module-dependent runtime tests skip unless `/dev/vpad-ctl` is
accessible and `vpad-sink-ctl` was built: the block first DESTROYs any
pad a previous run left behind (persistent pads would otherwise poison
every later name-based test, the SDL probe suite included), then
verifies creation, that `QUERY` reports an unchanged `birth_ms` across
a daemon restart (the pad survived, it was not recreated — kernel-sink
pads have no sysfs `device/uevent` to stat), that the restarted daemon
logs the re-adoption, and that an FF-capable fake source receives the
application-side upload round trip through the module; it then
DESTROYs its pads again and asserts the slot is empty on the way out.
The suite also asserts
the user documentation: `docs/USAGE.md` exists, documents every
subcommand and config key, and is linked from `README.md`.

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

Probe status: argument validation runs before any SDL call, so the
usage-error path (exit `2`) is testable everywhere. `list`, `info` and
`assert` (count, name, GUID, VID/PID/version, `--unique`, `--json`,
`--timeout`, and a heuristic `--xbox-mapping` check that the SDL mapping
string places A on button 0 and X on button 2) are implemented.
`list --json` emits an object envelope: `{"gamepads": [ ... ]}`.
The probe compiles against the released SDL3 API (`SDL_JoystickID`
gamepad ids, `SDL_GetGamepadStringForType`, `gdevice`/`gbutton`/`gaxis`
event union members).

`watch` is implemented: it opens the target pad (by `--name`, or
the first gamepad), polls SDL events for `--duration` seconds (default 5),
records gamepad button/axis change and device-removed events with
millisecond timestamps, prints them (`--json` supported) and fails with
exit `1` when `--expect-changes N` is given and fewer changes were
observed.

`rumble` is implemented: it opens the target joystick (by
`--name` or `--index` in joystick enumeration order), calls
`SDL_RumbleJoystick` with `--strong`/`--weak` (0xffff scale, validated
before SDL init) for `--duration` milliseconds (default 500) and exits
`1` when SDL rejects the effect. Against a vpad this exercises the
daemon's FF bridge through SDL's evdev FF backend: an unanswered upload
would block SDL until the kernel's 30 s timeout.

### 12.3 Manual test matrix

- `evtest`, `jstest`, `vpad-sdl3-probe list`/`watch`, `fftest`;
- Cemu: `SDLController` lists the pad and buttons map;
- PCSX2: automatic mapping and rumble;
- Steam: native game, Proton game, non-Steam emulator, SIAPI game;
- SteamOS/Steam Deck: user service and controller access;
- four physical controllers of different models;
- suspend/resume and hotplug.

### 12.4 `vpad doctor` environment health check

`vpad doctor [--config F] [--input-dir DIR] [--uinput-path NODE]` is a
read-only check of everything that commonly breaks vpad:

- the uinput node exists and is openable read-write (the FF bridge
  needs to read control events back, RESEARCH §6.3); missing → load
  the module; not accessible → `vpad` group + udev rule guidance. With
  `sink = kernel` (§5.6) a missing uinput node is only a note — it
  matters just for the fallback;
- with `sink = kernel`, the control node (`sink_path` or
  `/dev/vpad-ctl`) exists and is openable read-write; otherwise a
  problem naming the node (module not loaded / `99-vpad-ctl.rules`
  missing, §5.6);
- the input directory is openable and its event nodes are readable
  (aggregated `input`-group guidance instead of one line per node);
- Steam Input virtual pads (`28de:11ff`) present → duplicate-event
  warning (this is §11's "detect Steam virtual pads" requirement);
- build-time classification backend (libudev vs capability fallback,
  informational) and whether the daemon's query socket is reachable
  (informational: `doctor` also runs before the daemon ever starts).

Exit contract (pinned, tested): `0` = no problems, `1` = at least one
problem, `2` = usage error. `ok:`/`problem:`/`info:` prefixed lines
plus a final `doctor: N problem(s), M note(s)` summary.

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

Scheduled work lives in PLAN.md (Milestone 5: four slots, sticky/fixed
policies, persistence across daemon restarts via a small kernel sink,
the profile attach/map CLI and `docs/USAGE.md`). Not scheduled:

- DSU server for Cemu motion.
- `uhid` output backend for DS4/DualSense/Switch Pro identity, motion and
  touchpads.
- Per-application profiles.
- Control CLI/GUI (`vpad reload`, live editing); `vpad list`,
  `vpad discover` and `vpad doctor` exist, with live
  source-to-slot bindings served by the §4.6 query socket.
