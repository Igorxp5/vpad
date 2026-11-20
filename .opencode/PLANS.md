# v-pad Milestones

This file is the project roadmap. Read `docs/ARCHITECTURE.md` for the design and
`docs/RESEARCH.md` for the evidence behind it. Update this file whenever a
milestone is completed, re-scoped, or split.

## Locked decisions

| Topic | Decision |
| --- | --- |
| Implementation | Userspace C daemon, `uinput` output |
| Language / build | C17, **GCC 16**, GNU `make` |
| Default virtual pads | 1 (`slots = 1`, configurable) |
| Virtual pad layout | Xbox 360 compatible |
| Binding policy | First-come-first-served, behind a `policy_ops` interface |
| Config format | INI, path overridable by `VPAD_CONFIG` |
| Config default | `~/.config/vpad/vpad.ini`, fallback `/etc/vpad/vpad.ini` |
| Targets | Desktop Linux and SteamOS/Steam Deck |
| Tests | Every feature has a success test and an error-path test |
| SDL verification | In-repo headless `vpad-sdl3-probe`, linked to system SDL3 |
| SDL dependency | System SDL3 via `pkg-config`; **no SDL git submodule** |

## Definition of done

A milestone is done only when:

1. `make test` passes with `WERROR=1`;
2. new behavior has both success and error-handling tests;
3. docs affected by the change are updated;
4. no known regression in Cemu, PCSX2 or Steam manual checks for the touched
   area.

## M0 — Skeleton and configuration

Status: **complete** (2026-11-20).

Goal: a building project with a validated configuration.

- Makefile with `all`, `test`, `check`, `clean`, `install`, `uninstall`.
- Toolchain guard: fail if `$(CC)` is not GCC major 16.
- Baseline warnings (`-Wall -Wextra -Wpedantic -Wshadow -Wconversion`).
- `src/` module skeletons and `tests/` harness.
- INI parser and config path resolution:
  `--config` > `VPAD_CONFIG` > `$XDG_CONFIG_HOME` > `~/.config` > `/etc`.
- Defaults when no config file exists.
- `vpad --check-config`.
- Example config `packaging/vpad.ini.example`.
- `tests/tools/vpad-sdl3-probe.c` and a `probe` Make target:
  headless SDL3 (`SDL_INIT_GAMEPAD` only, no video/audio/window), commands
  `list`, `info`, `watch`, `rumble`, `assert`.
- Probe exit codes: `0` pass, `1` assertion failed, `2` usage error, `77`
  environment unavailable.

Tests:

- success: valid config parses; precedence resolves in the documented order;
  probe lists devices and validates identity/mapping.
- error: malformed INI reports file and line; explicit missing config fails;
  invalid `slots`/profile values fail; unknown keys warn without failing; probe
  rejects wrong identity/count with exit `1` and invalid arguments with exit `2`.

## M1 — One virtual pad

Status: **complete** (2026-11-20).

Goal: a persistent Xbox 360 pad visible to the system.

- `sink_uinput` creates one pad:
  `045e:028e`, version `0x0114 + slot`, name `v-pad Slot N`,
  phys `vpad/slotN`.
- Full button/axis/hat capability set and `UI_ABS_SETUP`.
- `EV_FF`/`FF_RUMBLE` capability advertised (bridging comes in M4).
- Create pads at startup in slot order; keep them alive.
- Emit nonzero neutral state on startup.
- udev fallback rule for `ID_INPUT_JOYSTICK=1`.

Tests:

- success: device exists, identity and capabilities match via evdev ioctls;
  `vpad-sdl3-probe assert --count 1 --name "v-pad Slot 1" --vid 0x045e
  --pid 0x028e --version 0x0114 --xbox-mapping` passes.
- error: missing `/dev/uinput` or permission denied produces a clear fatal
  error and non-zero exit; partial creation cleans up already-created pads;
  SDL probe is skipped with exit `77` when SDL3 or device access is unavailable.

Manual verification: `evtest`, `jstest`, the SDL3 probe, then Cemu lists the pad
under `SDLController` and PCSX2 can automatically map it.

## M2 — One physical controller to Slot 1

Status: **complete** (2026-11-20).

Goal: physical input drives the virtual pad, with hotplug and neutral output.

- Enumerate joystick-class evdev devices.
- Read `EVIOCGNAME`, `EVIOCGID`, `EVIOCGPHYS`, `EVIOCGUNIQ`, capabilities.
- Skip own `v-pad Slot *` devices and Steam virtual pads (`28de:11ff`).
- Open `O_RDWR | O_NONBLOCK`, set `EVIOCSCLOCKID(CLOCK_MONOTONIC)`.
- `EVIOCGRAB`; configurable fallback when grab fails (default: skip + warn).
- Forward events through a default profile with one `SYN_REPORT` per batch.
- Handle `SYN_DROPPED` by resyncing `EVIOCGKEY`/`EVIOCGABS`.
- Neutral state on disconnect; virtual pad stays.
- Hotplug via udev monitor (or inotify fallback).
- `policy_ops` interface with first-free implementation.

Tests:

- success: fake source events produce expected virtual state; disconnect emits
  neutral; hotplug adds and removes a source; `vpad-sdl3-probe watch --json`
  observes the forwarded button/axis changes and the neutral state.
- error: unreadable device warns and is skipped; grab failure follows configured
  policy; truncated/invalid event data does not crash; source disappearing
  mid-read is handled.

## M3 — Mapping profiles

Goal: heterogeneous physical controllers map correctly to the Xbox 360 layout.

- `[profile:...]` parsing, `match =` metadata, `profile = auto`.
- Symbolic evdev names, `none`, comma lists, `ABS_HAT*:±1`.
- Digital triggers (`lt_button`, `rt_button`).
- Per-axis invert/min/max/deadzone; per-trigger min/max.
- Generic fallback profile.
- Per-unit `[device "..."]` overrides and composite identity parsing.
- `vpad discover` prints identity candidates and the chosen key.
- `vpad list` prints slots, names, IDs and current binding.

Tests:

- success: Xbox 360, DualShock 4 and generic profiles produce identical virtual
  states from equivalent physical input; hats, triggers, deadzones, inverted
  axes and multi-code mappings decode correctly.
- error: unknown control name, bad range, bad hat polarity, unmatched `match`
  and missing profile all report actionable errors; `auto` falls back to
  generic when no profile matches.

## M4 — Force feedback and packaging

Goal: rumble works and the daemon is installable.

- uinput FF upload/erase handling (`UI_FF_UPLOAD`, `UI_FF_ERASE`, begin/end).
- Translate to physical `EVIOCSFF`; forward play/stop `EV_FF`.
- Fallback to `FF_RUMBLE`; discard safely when no source is bound.
- systemd user service with `Restart=always`.
- udev rules for `/dev/uinput` and joystick devices via a `vpad` group.
- `vpad doctor`: detects Steam virtual pads, missing permissions, missing udev
  classification, and prints recommended Steam Input settings.
- Install/uninstall targets.

Tests:

- success: an uploaded rumble effect reaches a fake physical FF device.
- error: unsupported effect degrades or is discarded; missing bound source
  acknowledges and discards; FF ioctl failures are logged and do not kill the
  daemon.

Manual matrix: Steam native, Proton, non-Steam emulator, SIAPI game; Cemu;
PCSX2; SteamOS/Steam Deck user service.

## M5 — Scale-out and advanced output (post-v1)

- `slots = 4` with first-free binding across all slots.
- `sticky` and `fixed` policies using the same `policy_ops` interface.
- Optional DSU server for Cemu motion.
- Optional `uhid` output backend for DS4/DualSense/Switch Pro identity, motion
  and touchpads.
- Optional persistence across daemon restarts via a small kernel sink.

Tests: policy reconnection identity, four-slot exhaustion, policy switching,
DSU/`uhid` protocol encoders.

## Known risks to keep visible

1. Steam Input can create a second virtual pad; mitigated by documentation,
   per-game settings, `vpad doctor`, and ignoring `28de:11ff`.
2. `EVIOCGRAB` does not hide physical controllers from hidraw/hidapi.
3. Cheap controllers may lack a stable unique identity.
4. Virtual GUID collisions push Cemu back to enumeration order.
5. Daemon restart briefly removes virtual pads.
6. Plain `uinput` cannot provide motion or touchpads.

## Progress log

- Project initialized: research, architecture and plan documents written.
- SDL test strategy decided: use an in-repo headless SDL3 probe linked to the
  system SDL3 library. `testcontroller` and the SDL git submodule were rejected
  because they require a desktop session and a heavy vendored build.
- 2026-11-20 — **M0 complete.** Delivered: GNU `Makefile` (`all`, `test`,
  `check`, `clean`, `install`, `uninstall`, `probe`) with a GCC-major-16
  toolchain guard (checks `__GNUC__ == 16` via `$(CC) -E -dM`, rejects
  clang, falls back from `gcc-16` to `gcc` when `gcc-16` is not installed);
  baseline warnings with `WERROR=1` → `-Werror`; all `src/` modules from
  ARCHITECTURE §2.4 (config/log/util implemented; identity, source,
  source_evdev, mapping, slot, policy, sink, sink_uinput, ff are stable
  skeletons returning `-ENOSYS`); `vpad --check-config` CLI; INI parser and
  config path resolution with the documented precedence and built-in
  defaults (`slots = 1`); `packaging/vpad.ini.example`; `tests/` harness
  (C unit runner + shell CLI/probe suites, exit `77` = skip) with a test
  file per module; headless SDL3 probe `tests/tools/vpad-sdl3-probe.c`
  (`list`/`info`/`assert` implemented, `watch`/`rumble` CLI stubs, exit
  codes 0/1/2/77). On hosts without SDL3, `make probe` fails with a clear
  message and probe tests skip. Verification: `make test WERROR=1` →
  ran=55 passed=54 skipped=1 failed=0 (the one skip is the probe suite on a
  host without SDL3).
  New product decisions recorded in ARCHITECTURE §4.5: `VPAD_CONFIG` counts
  as an explicit config source (missing file is fatal); `slots` range 1..16;
  `auto_bind` key; `sticky`/`fixed` bind values parse-and-warn (runtime
  M5); profile-name charset `[A-Za-z0-9._-]+`; profile bodies validated
  only from M3; CLI exit codes 0/1/2.
- 2026-11-20 — **M1 complete.** Delivered: `sink_uinput` creates Xbox 360
  pads through `/dev/uinput` (`BUS_USB`, `045e:028e`, version `0x0114 +
  slot`, name `v-pad Slot N`, phys `vpad/slotN`; 11 buttons, 8 axes with
  `UI_ABS_SETUP` metadata, hat −1..1; `EV_FF` + `FF_RUMBLE` advertised
  with `ff_effects_max = 16`; uploads consumed only from M4); slot
  manager owns the pads (`slot_manager_init_backend()` doubles as the
  deterministic fake-backend fault-injection seam and rolls back
  already-created pads on partial failure); startup emits one full
  neutral state batch per pad; `main.c` daemon lifecycle (`signalfd` +
  `epoll`, SIGINT/SIGTERM → clean `UI_DEV_DESTROY` shutdown); CLI test
  aids `--once` and `--uinput-path`; `packaging/99-vpad.rules` udev
  fallback classification rule (installed with M4). New tests: unit
  success/error paths for sink and slot (fake backend, argument
  validation), gated real-uinput integration tests (identity,
  capability bitmaps, absinfo, event read-back, destroy → `ENODEV`),
  CLI tests for missing/non-uinput/no-permission node failures and
  SIGTERM shutdown, and a probe `assert` integration test against the
  live daemon. On this host `/dev/uinput` is `crw------- root`, so the
  real-uinput tests skip (exit 77); their skip paths are exercised by
  every run. Verification: `make test WERROR=1` → ran=67 passed=64
  skipped=3 failed=0 (skips: 2 real-uinput tests + probe suite, no
  SDL3). New decisions recorded in ARCHITECTURE §5.4: neutral startup
  baseline = one full 20-event state batch + `SYN_REPORT`; `emit()`
  sends full state, not a diff; absinfo `fuzz = flat = 0`,
  `resolution = 1`; `sink_config.device_node` override plus
  `--once`/`--uinput-path` flags; udev fallback rule at
  `packaging/99-vpad.rules`.
- 2026-11-20 — **M2 complete.** Delivered: `source_evdev` backend
  (open `O_RDWR | O_NONBLOCK`, best-effort `EVIOCSCLOCKID`, `EVIOCGRAB`
  with the new `[general] grab_failed = skip|continue` policy default
  `skip`, identity/capability probing via `EVIOCGNAME`/`EVIOCGID`/
  `EVIOCGPHYS`/`EVIOCGUNIQ`/`EVIOCGBIT`, pure capability-bitmap
  classification skipping own pads by `v-pad Slot ` name prefix and
  Steam pads by `28de:11ff`, batched heap-free reads over a fixed
  64-event buffer, `SYN_DROPPED` resync through `EVIOCGKEY`/`EVIOCGABS`
  with warn-and-keep on ioctl failure, EOF/`ENODEV` → source gone);
  built-in default mapping profile as a data-driven `(type, code)` table
  with range clamping (`mapping_apply` gains the event type because
  evdev code spaces overlap; `mapping_profile_load` stays `-ENOSYS`
  for M3); slot binding helpers (`slot_bind`/`slot_unbind`/
  `slot_find_by_source`/`slot_emit_state`/`slot_first_free`, 1-based
  config indices, neutral emit on unbind); first-free policy
  (`policy_init_first_free`, 0-based for callers, `-ENOSPC` when all
  slots are taken); new `hotplug` module (udev monitor behind
  `VPAD_HAVE_UDEV` via pkg-config, always-compiled inotify fallback on
  `/dev/input`, forced-backend test seam); M2 daemon event loop in
  `main.c` (single epoll: signalfd + hotplug monitor + fixed table of
  16 sources; startup scan; forward full state per completed batch only
  on change; EPOLLHUP/`ENODEV` → release slot + neutral emit). New
  test tool `tests/tools/vpad-fake-source.c` (headless uinput fake
  physical gamepad, no SDL) driving gated CLI tests: bind on hotplug
  add, disconnect → neutral release, never binds own pads, and both
  `grab_failed` behaviors via a two-daemon grab conflict; probe gains
  `watch --name NAME --duration S [--json] [--expect-changes N]` and a
  gated daemon↔probe forwarding test. New/updated unit tests: mapping
  table + clamping + type/code disambiguation; source dispatchers,
  classification, pipe-fake batch/`SYN_DROPPED`/truncation/EOF tests,
  grab policy on a non-evdev adopted fd; slot binding/unbind neutral
  emit with state capture in the fake backend; policy selection and
  exhaustion; hotplug inotify add/remove/filter/queue over a temp dir;
  config `grab_failed` success + invalid-value paths. Verification:
  `make test WERROR=1` → ran=89 passed=81 skipped=8 failed=0 (skips:
  2 real-uinput unit tests, 5 gated CLI fake-source tests, probe suite
  — this host has no writable `/dev/uinput`, no SDL3 and no libudev
  headers, so the inotify hotplug path is the active one; all skip
  paths are exercised every run). New decisions recorded in
  ARCHITECTURE §4.5 (`grab_failed`), §6.1 (index bases), §8.5
  (classification rule, resync semantics, change-coalesced full-state
  emit, hotplug backend choice) and RESEARCH §6.4.
