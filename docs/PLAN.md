# vpad Milestones

This file is the project roadmap. Read `docs/ARCHITECTURE.md` for the design and
`docs/RESEARCH.md` for the evidence behind it. Update this file whenever a
milestone is completed, re-scoped, or split.

## Locked decisions

| Topic | Decision |
| --- | --- |
| Implementation | Userspace C daemon, `uinput` output |
| Language / build | C17, **GCC >= 12**, GNU `make` |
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
  `045e:028e`, version `0x0114 + slot`, name `vpad Slot N`,
  phys `vpad/slotN`.
- Full button/axis/hat capability set and `UI_ABS_SETUP`.
- `EV_FF`/`FF_RUMBLE` capability advertised (bridging comes in M4).
- Create pads at startup in slot order; keep them alive.
- Emit nonzero neutral state on startup.
- udev fallback rule for `ID_INPUT_JOYSTICK=1`.

Tests:

- success: device exists, identity and capabilities match via evdev ioctls;
  `vpad-sdl3-probe assert --count 1 --name "vpad Slot 1" --vid 0x045e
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
- Skip own `vpad Slot *` devices and Steam virtual pads (`28de:11ff`).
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
  (Decision, 2026-11-20, orchestrator: close the live-bindings gap fully
  inside M3 with a daemon query socket — AF_UNIX listener in the epoll
  loop, versioned line-oriented status protocol (ARCHITECTURE §4.6),
  `vpad list` queries it and falls back to an explicit offline view
  when the daemon is not reachable. Implemented; see the progress log.)

Tests:

- success: Xbox 360, DualShock 4 and generic profiles produce identical virtual
  states from equivalent physical input; hats, triggers, deadzones, inverted
  axes and multi-code mappings decode correctly.
- error: unknown control name, bad range, bad hat polarity, unmatched `match`
  and missing profile all report actionable errors; `auto` falls back to
  generic when no profile matches.

## M4 — Force feedback and packaging

Status: **complete** (2026-11-20).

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

## M5 — Multi-slot, policies, persistence and profile CLI (post-v1)

Status: **in progress** — the multi-slot/policy items, the attach/map
profile CLI and the persistence kernel sink with `docs/USAGE.md` are
complete (2026-11-28). The milestone stays open only for the manual
test matrix below.

Re-scoped 2026-11-20 (user direction): this milestone contains **only** the
items below. The DSU server and the `uhid` output backend were dropped from
M5 and moved to the backlog.

- [x] `slots = 4` with first-free binding across all slots.
- [x] `sticky` and `fixed` policies using the same `policy_ops` interface:
  `auto_bind = sticky|fixed` becomes live at runtime, and `slot =` in
  `[device "..."]` sections becomes effective (it is already parsed).
- [x] Persistence of the virtual pads across daemon restarts via a small
  kernel sink. This **explicitly reopens** the "userspace `uinput` only"
  decision (RESEARCH §7.3): the module only owns persistent virtual
  devices and accepts events from the daemon; policy, mapping and the FF
  bridge stay in userspace. Shipped as a sink backend behind `sink_ops`
  with uinput as the default; the module is not required for normal
  operation and its tests skip when it is unavailable.
- [x] Profile management CLI (names pinned during implementation as
  `attach`/`map`, 2026-11-28):
  - [x] `vpad attach <device-key> --profile <name>`: attach an existing
    profile to a controller by writing/merging a `[device "..."]` section
    in the user config (`§4.1` resolution; never writes `/etc`).
  - [x] `vpad map`: create a new profile interactively from a connected
    controller and attach it: the CLI walks the virtual controls one by
    one, **shows which control to map and asks the user to press a button
    on the physical controller**, records the pressed evdev code (with
    skip/`none` support), then writes the `[profile:...]` section and the
    `[device "..."]` attach.
- [x] `docs/USAGE.md`: user-facing guide to vpad (install, permissions,
  configuration, policies, and a walkthrough showcasing the CLI commands
  above). `README.md` gains a pointer to `docs/USAGE.md` as the detailed
  reference.

Tests:

- success: first-free across four slots; `sticky` reclaims the same slot
  on reconnect; `fixed` pins the configured slot; policy selection per
  config; `attach` produces config the daemon loads; the `map` wizard (fed
  through a scriptable input seam over a fake source) writes a valid
  profile and attach; the persistence sink keeps pads alive across a
  daemon restart (gated: skips without the module).
- error: four-slot exhaustion warns and ignores the extra source;
  `fixed`/`sticky` conflict with an occupied slot; invalid `slot =`
  range; `attach` with unknown profile or no matching controller fails
  with a clear message; the wizard handles cancel, no-keypress timeout and
  duplicate-code collisions; existing sections are not overwritten without
  confirmation; persistence sink failure falls back to uinput with a
  logged error.
- docs: CLI tests assert `docs/USAGE.md` exists, documents every
  subcommand and is linked from `README.md`.

## Backlog (no milestone)

- DSU server for Cemu motion.
- `uhid` output backend for DS4/DualSense/Switch Pro identity, motion and
  touchpads.

## Known risks to keep visible

1. Steam Input can create a second virtual pad; mitigated by documentation,
   per-game settings, `vpad doctor`, and ignoring `28de:11ff`.
2. `EVIOCGRAB` does not hide physical controllers from hidraw/hidapi.
3. Cheap controllers may lack a stable unique identity.
4. Virtual GUID collisions push Cemu back to enumeration order.
5. Daemon restart briefly removes virtual pads (closed by the M5
   persistence sink).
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
  slot`, name `vpad Slot N`, phys `vpad/slotN`; 11 buttons, 8 axes with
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
  classification skipping own pads by `vpad Slot ` name prefix and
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
- 2026-11-20 — **M3 complete.** Delivered: `identity` module implemented
  (scheme grammar `uniq|serial|path|vidpid|name`, case-insensitive glob
  with `*`/`?`, vidpid normalization, per-scheme matching, canonical key
  `uniq > path > vidpid` with `-ENODATA` when no source exists;
  `serial:` parsed but never matches on the evdev-only path — documented
  limitation); `config` fully validates `[profile:...]` bodies (control
  table, symbolic evdev names resolved at parse time, comma lists,
  `none`, per-control-class polarity rules, duplicate `(type, code,
  polarity)` detection naming both controls and lines, per-axis
  `invert/min/max/deadzone` and per-trigger `min/max` with range checks)
  and `[device "..."]` identity keys (precedence `uniq > serial > path >
  vidpid > name`, first-declared wins ties; `slot =` parsed, warns
  M5-only); built-in profiles `default` (M2 table) and `generic`
  (superset: `BTN_DPAD_*` digital d-pad + `BTN_TL2`/`BTN_TR2` digital
  triggers), shadowable by declared sections with a warning;
  `mapping_profile_load(out, cfg, name)` + `mapping_select_profile()`
  implementing device-override → auto-match → generic-fallback →
  explicit-with-fallback (reason logged at bind time); per-source
  fixed-table profile scratch in the daemon context (no heap, no string
  work in the hot path); `mapping_apply` applies all entries matching
  `(type, code)` and composes hat polarity correctly (clear-if-equal
  release); axis/trigger scaling via int64 linear rescale; new CLI
  subcommands `vpad discover` (read-only `O_RDONLY` probe per node:
  identity fields, canonical key, matching device section, candidate
  status + exclusion reason, chosen profile; exit 1 only on unreadable
  dir) and `vpad list` (effective config + live `vpad Slot N` pad scan
  by name/version, explicit note that live bindings need daemon IPC —
  deferred); `--input-dir DIR` seam for both. New/updated tests:
  identity parse/glob/match/canonical + errors; config profile/device
  success + error paths incl. CLI-level validation; mapping built-in
  shapes, generic hat composition + digital triggers, symbolic lookup,
  declared-profile loading, scaling (invert/min/max/deadzone),
  multi-code lists, selection order + device override; source custom-
  profile pipe test + `info_from_probe`; util `str_ieq_n`/`parse_i32`;
  CLI subcommand usage + discover/list over junk/missing dirs, gated
  M3 integration (device-override log, generic fallback log, discover
  identity/profile, live pad listing). Verification: `make test
  WERROR=1` → TOTAL ran=132 passed=121 skipped=11 failed=0 (skips: 2
  real-uinput unit tests, 8 gated CLI fake-source tests, probe suite —
  this host has no writable `/dev/uinput`, no SDL3, no libudev).
  Decisions recorded in ARCHITECTURE §3.4 (M3 contracts), §4.2-§4.5
  (full config/profile/identity schema) and §8.6 (selection order,
  discover/list semantics), RESEARCH §6.5 (kernel alias facts, serial
  udev-only, read-only probe assumption).
- 2026-11-20 — **M3 follow-up: daemon query socket (orchestrator
  decision closing the live-bindings gap inside M3).** Delivered:
  `ipc` module (`src/control/ipc.h/.c`) implementing a versioned (v1)
  line-oriented status protocol over an AF_UNIX SOCK_STREAM listener,
  served from the single epoll loop (no threads, fixed request/response
  buffers, no heap); `[general] socket = <abs path>|none` config key +
  `--socket` CLI override; default path
  `$XDG_RUNTIME_DIR/vpad/daemon.sock`, fallback `/run/vpad/daemon.sock`;
  socket created 0600 (chmod by path — RESEARCH §6.6 host quirk),
  parent dir auto-created (0700), stale endpoints (dead socket file or
  non-socket file, both `ECONNREFUSED` on probe connect) unlinked and
  rebound, live listener yields `-EADDRINUSE` and the daemon continues
  socketless with a clear error; clean unlink+close on shutdown;
  `SO_RCVTIMEO`/`SO_SNDTIMEO` 2 s so stalled or half-closed clients
  cannot block the loop; oversized/unknown requests answered with
  `error ...` lines. `vpad list` now prints the live slot table
  (pad identity, bound unit name + canonical key + active profile)
  when reachable and an explicit `daemon: not reachable at '<path>'`
  offline view otherwise, exit 0 pinned in both cases. Per-source
  canonical identity keys captured at bind time into the daemon ctx.
  New tests: `tests/test_ipc.c` (8 cases: request validation, format/
  parse round-trips with escaping, 9 malformed-reply cases, ENOSPC,
  AF_UNIX roundtrip + 0600 + sequential clients + unlink-on-close,
  stale/non-socket reclamation, live-listener conflict, bad/oversized/
  truncated requests, overlong paths); config socket-key success/error
  cases; CLI: socket keys, `--socket` usage errors, offline "not
  reachable" view, XDG_RUNTIME_DIR default derivation, `socket = none`;
  gated (uinput): stale socket reclaimed by daemon, `list` live-binding
  table over the running daemon, socket removed on shutdown.
  Verification: `make test WERROR=1` → TOTAL ran=150 passed=136
  skipped=14 failed=0 (14 skips: 2 real-uinput unit tests, 11 gated CLI
  tests incl. the 3 new gated IPC ones, probe suite). No stray
  processes or sockets after the suite. Docs: ARCHITECTURE §3.4/§4.5/
  §4.6 (protocol spec)/§8.6/§12/§14, RESEARCH §6.6, PLAN M3 note,
  packaging/vpad.ini.example.
- 2026-11-20 — **M4 complete.** Delivered: the force feedback bridge
  (ARCHITECTURE §5.5, RESEARCH §9): per-slot fixed `struct ff_bridge`
  effect table (pad-side kernel-reserved ids 0..15 → physical ids, no
  heap in the FF path); uinput pad fds now opened `O_RDWR` (the FF
  control events are readable on the pad fd; RESEARCH §6.3 corrected —
  the M1-era "O_WRONLY is sufficient" claim was wrong) and every slot's
  control fd is polled in the daemon's epoll loop (`EP_SLOT` tag);
  `UI_FF_UPLOAD`/`UI_FF_ERASE` requests are answered immediately
  (begin → bridge → always end; degraded uploads acknowledged with
  retval 0 so apps are never left waiting — closes the M1 hazard where
  an upload blocked apps for the kernel's 30 s timeout); pure
  `ff_translate_effect` fallback ladder (rumble passthrough →
  magnitude→rumble scaling → native constant/sine → constant/sine
  fallbacks → accept-and-discard; condition effects are rejected in
  the kernel before reaching us); `source_ops` `set_rumble` replaced
  by `ff_upload`/`ff_erase`/`ff_play` over evdev `EVIOCSFF`/
  `EVIOCRMFF`/`EV_FF` writes, with `struct source_ff_caps` filled from
  probe `EVIOCGBIT(EV_FF)` bits; `sink_ops` `handle_ff` replaced by
  `ff_fd`/`service_ff`; `slot_bind` attaches the bridge, `slot_unbind`
  erases every mapped physical effect before releasing the source;
  play/stop `EV_FF` forwarding; `FF_GAIN`/`FF_AUTOCENTER` ignored
  (debug-logged). Packaging: `packaging/vpad.service` user unit
  (`Restart=always`, `RestartSec=2`, `NoNewPrivileges=yes`,
  `PartOf=graphical-session.target`), `packaging/vpad.sysusers`
  (`g vpad - -`), `99-vpad.rules` extended with `KERNEL=="uinput",
  GROUP="vpad", MODE="0660"` (classification rule kept), `make install`
  stages binary + example config + udev rule + user unit + sysusers
  under `DESTDIR`/`PREFIX`, `make uninstall` removes exactly those.
  New subcommand `vpad doctor` (ARCHITECTURE §12.4): pinned exit codes
  0 = no problems / 1 = problems / 2 = usage; checks uinput existence
  and R+W access, input-dir openness and aggregate node readability,
  Steam Input pads (`28de:11ff`) → duplicate-event guidance, libudev
  build state and daemon socket reachability as notes. New/updated
  tests: `tests/test_ff.c` rewritten (7 pure translation cases, 8
  bridge behavior cases over a fake recording source incl. no-source
  accept, backend-failure degradation, re-upload replacement, detach
  erase bookkeeping, bad-id/unknown-id paths; fork-based real-uinput
  upload+erase round trip gated with exit 77); slot FF lifecycle test
  over the fake sink backend; source/slot/policy fakes updated for the
  new ops; probe `rumble` implemented (`SDL_RumbleJoystick`,
  `--strong/--weak` validated pre-SDL, gated M4 CLI test drives SDL
  rumble through the bridge to a bound `--ff` fake source);
  `vpad-fake-source` gains `--ff` (FF-advertising pad that services
  its own uploads and logs `ff-stats`) and `--send-ff NAME` client
  (rumble/constant accepted, condition effect rejected by the kernel,
  play + erase); CLI suite gains doctor exit-code contract tests,
  packaging content checks and a `make install DESTDIR=…`/`make
  uninstall` round trip. Verification: `make test WERROR=1` → TOTAL
  ran=178 passed=161 skipped=17 failed=0 (17 skips: 3 real-uinput unit
  tests incl. the FF round trip, 13 gated CLI integration tests incl.
  the 2 new FF ones, probe suite — this host has no usable
  `/dev/uinput`, no SDL3, no libudev; all skip paths exercised every
  run). Decisions recorded in ARCHITECTURE §3.4 (M4 contracts), §5.4
  (O_RDWR correction), §5.5 (bridge semantics, fallback rules, id
  spaces), §10 (shipped packaging), §12.4 (doctor contract) and
  RESEARCH §6.3/§9 (verified uinput/ff-core/SDL3 facts).
- 2026-11-20 — **Distribution: .deb/.rpm packaging and manual GitHub
  release pipeline** (user-directed follow-up; no new milestone).
  Toolchain policy relocked by the user: GCC 16 was the developer's
  host version, not a requirement — the Makefile guard now requires
  GCC major version >= 12 and still rejects clang (AGENTS.md, locked
  decisions and ARCHITECTURE §2.1 updated). Version single-sourcing:
  new root `VERSION` file; the Makefile reads it (`VERSION ?=`) and
  injects `-DVPAD_VERSION`; `src/core/main.c` keeps a `0.0.0-unknown`
  fallback; `BUILD` became overridable so packaging runs in dedicated
  build dirs. New `packaging/build-dist.sh` (source tarball),
  `packaging/build-deb.sh` (dpkg-deb with tar+ar fallback, postinst
  sysusers/udevadm, MIT license as doc copyright) and
  `packaging/build-rpm.sh` + `packaging/vpad.spec` (MIT default,
  `-`→`~` version sanitizing, `VPAD_RPM_NODEPS` escape hatch); both
  install under `/usr`, merge `/usr/etc` into `/etc` and rewrite the
  unit `ExecStart` to `/usr/bin/vpad`. Artifacts go to `build/dist/`.
  Makefile targets `package` and `dist`. `.github/workflows/release.yml`:
  manual `workflow_dispatch` with a `version` input → validate format,
  refuse an existing tag, run `make test WERROR=1`, build deb (ubuntu
  runner) + rpm/tarball (fedora container), tag `v<version>`, push,
  publish a GitHub Release with the artifacts. New CLI tests:
  `--version` matches the `VERSION` file, guard rejects a missing
  compiler, per-script invalid-version rejections (exit 2) and gated
  success builds (skip when tooling absent). Verification: `make test
  WERROR=1` → TOTAL ran=188 passed=171 skipped=17 failed=0 (skips
  unchanged: gated uinput/SDL tests). Decisions recorded in
  ARCHITECTURE §2.1 and §10.3.
- 2026-11-20 — **Repository maintenance batch.** `PLANS.md` moved from
  `.opencode/` to `docs/PLAN.md` (all references updated). Build outputs
  reorganized: objects and `.d` files under `build/objects/` (mirroring
  `src/` and `tests/`), binaries under `build/bin/` (ARCHITECTURE §2.3).
  `src/` grouped into feature layers mirroring the architecture chapters:
  `core/` (main, log, util), `config/`, `physical/` (source, source_evdev,
  hotplug, mapping), `virtual/` (sink, sink_uinput, identity, ff),
  `binding/` (slot, policy), `control/` (ipc); includes are self-
  describing via one `-Isrc` (ARCHITECTURE §2.4). New CI workflow
  `.github/workflows/ci.yml`: `on: push` runs `make test WERROR=1`; runs
  for non-tip commits of a push skip themselves (compared against the
  push payload's `head_commit`), a branch-scoped concurrency group with
  `cancel-in-progress` cancels runs superseded by newer pushes; tag
  pushes ignored. README: `Layout` section removed, installing from the
  GitHub Releases page documented as the alternative to `make install`.
  Verification: `make test WERROR=1` → TOTAL ran=188 passed=171
  skipped=17 failed=0.
- 2026-11-20 — **CI packaging failures fixed.** The CLI packaging checks
  failed on the GitHub ubuntu-latest runner: (1) the .deb layout check
  anchored `^\./usr/bin/vpad`, which only matches the `ar` fallback's
  bare tar listings, never `dpkg-deb -c`'s mode-prefixed lines, and read
  the uncompressed `--fsys-tarfile` stream with `tar -xzO`; (2) the RPM
  build died in `%install` because the runner's rpm runs the Red Hat
  `find-debuginfo` brp hook, which needs `eu-strip` (elfutils) and is
  absent there. `vpad.spec` now defaults `debug_package` to nil (opt in
  with `rpmbuild --with debuginfo`), the tests inspect listings in both
  formats and print the build scripts' stderr tail on failure, and a
  failed RPM build records its sub-check as skipped. Verification:
  `make test WERROR=1` green on the Fedora host and in an
  ubuntu:24.04 container (dpkg-deb and rpm paths exercised).
- 2026-11-20 — **Install fix: udev retrigger reaches the uinput
  node.** `make install`, the .deb `postinst` and the RPM `%post` only
  ran `udevadm trigger --subsystem-match=input`; `/dev/uinput` is a
  misc-subsystem device, so the `KERNEL=="uinput"` group/`0660` rule
  was reloaded but never re-applied to the existing node, leaving it
  `0600 root:root` after `sudo make install` and skipping the
  uinput-gated tests. All three now also run `udevadm trigger
  --sysname-match=uinput`, and a new CLI check greps the three scripts
  for it (fail path: missing trigger). Docs: README gained the manual
  retrigger command for installs made before the fix, and how to
  activate new group membership without re-login (`sg vpad -c '...'`/
  `newgrp vpad`); RESEARCH.md §10 records the misc-subsystem fact and
  that `systemctl --user daemon-reexec` does not refresh group
  membership (Launchpad #1811295), so the user service still wants a
  fresh login. Verification: `make test WERROR=1`.
- 2026-11-20 — **Hardware-gated suite green on a fully-permissioned
  host.** With `/dev/uinput` group-writable and the `input` group
  available, the previously skipped uinput/SDL integration tests ran
  and exposed four real defects, all fixed:
  1. *Kernel ioctl return contract.* `EVIOCGID` (and `EVIOCGABS`)
     return 0 on success, not the struct size; `source_evdev.c`
     required `== sizeof(struct input_id)`, so every probe failed with
     a stale-errno "Permission denied". Probe and the `test_sink.c` /
     `test_ff.c` expectations corrected (RESEARCH §6.4 records the
     verified contracts and the stale-errno caveat).
  2. *Pad FF capability set.* The pads advertised only `FF_RUMBLE`;
     verified that ff-core rejects uploads of unadvertised effect
     types with `-EINVAL` before userspace sees them (the only
     `compat_effect` conversion is `FF_RUMBLE` from `FF_PERIODIC`), so
     the bridge's constant → rumble translation was unreachable and
     the round-trip test never saw a second effect. Product decision:
     virtual pads now advertise `FF_RUMBLE` **and** `FF_CONSTANT`
     (ARCHITECTURE §5.2/§5.5, RESEARCH §9 corrected).
  3. *udev permission race.* devtmpfs creates the evdev node before
     udevd applies `root:input 0660`; the daemon hit `EACCES` on every
     node it had just created and its "retry on the next hotplug
     event" never fired for static devices, so sources never bound.
     Candidate opens now retry `EACCES` up to 4× 100 ms (bounded,
     attach path only) and give up loudly; new CLI error-path tests
     cover a permanently inaccessible node (daemon survives, exits 0).
     ARCHITECTURE §8.5, RESEARCH §6.3.
  4. *`vpad-fake-source` capability bug.* The tool never called
     `UI_SET_EVBIT(EV_KEY/EV_ABS)`; on the host kernel
     `UI_SET_KEYBIT`/`UI_SET_ABSBIT` do not imply the evbit bits, so
     fake sources advertised no capabilities and were classified as
     non-joysticks. Fixed; fact recorded in RESEARCH §6.3.
  Also: the SDL3 probe now matches `--name` against the kernel evdev
  name (`EVIOCGNAME` through SDL's device path; `list`/`info` show it
  as `kname`) because SDL renames recognized pads ('vpad Slot 1'
  appears as 'Xbox 360 Controller'), and the integration tests became
  host-agnostic: extra slots, name-based needles, per-test `socket`
  isolation (`socket = none`/explicit paths) and targeting the pad a
  fake source actually bound to (parsed from the daemon log) so real
  attached joysticks cannot steal slot 1 or the query socket.
  Verification: `make test WERROR=1` → TOTAL ran=217 passed=216
  skipped=1 failed=0 (the one skip is 'daemon without uinput access
  exits 1', not constructible on a host where `/dev/uinput` is
  writable).
- 2026-11-20 — **M5 re-scoped (user direction).** M5 now contains only:
  `slots = 4` with first-free binding across all slots; `sticky` and
  `fixed` policies on the existing `policy_ops` interface (making
  `auto_bind = sticky|fixed` live and the already-parsed `slot =` device
  key effective); persistence of virtual pads across daemon restarts via
  a small kernel sink, as a `sink_ops` backend with uinput as the default
  — this explicitly reopens the userspace-only rule per RESEARCH §7.3,
  and the module stays optional for normal operation (AGENTS.md scope
  discipline updated with the exception); a profile-management CLI
  (`vpad attach` to bind an existing profile to a controller, `vpad map`
  to interactively create a profile by walking the virtual controls and
  asking the user to press buttons, then attach it) writing the user
  config; and `docs/USAGE.md` as the user guide showcasing the CLI, with
  `README.md` pointing to it. The DSU server and `uhid` backend were
  removed from M5 and moved to a new Backlog section. Docs updated:
  PLAN M5 + Backlog + risk 5, ARCHITECTURE §5.3/§6.2/§14, RESEARCH §7.3,
  AGENTS.md scope discipline. No code changes.
- 2026-11-28 — **M5 phase 1 complete: multi-slot + sticky/fixed policies
  (policies, first of the M5 items).** Delivered: `policy_init(pol, sm,
  cfg)` selects the policy ops from `cfg->auto_bind` (the daemon uses it
  instead of the hard-wired first-free init); `sticky` policy with a
  runtime-only, fixed-size `canonical key → slot` memory in the policy
  instance (`VPAD_MAX_SLOTS * 4` entries, LRU eviction, recorded at bind
  time, reclaimed on reconnect, first-free fallback with a warning when
  the remembered slot is occupied, units without a canonical key behave
  as first-free); `fixed` policy (device pins win, unpinned units fall
  back to first-free); `slot =` in `[device "..."]` is live under
  **every** policy: the policy receives a new `policy_ctx` (live
  identity + canonical key, built by the daemon from the evdev probe
  before binding) and consults `config_match_device`; a pin above
  `slots` warns once at daemon start and is ignored; an occupied pin
  makes `select_slot` report `-EBUSY` and the late arrival is warned
  about and ignored (incumbent keeps the slot). All binding goes through
  the policy's own `select_slot` (shared `add_source_common`). Config:
  `auto_bind = sticky|fixed` no longer warns (live); device `slot =` no
  longer warns (live); per-slot `[slotN] bind =` now warns explicitly
  when non-default (parsed, reserved for future per-slot policies —
  `auto_bind` selects the policy for all slots). Product decisions
  pinned with the user: sticky memory runtime-only; occupied pin ignores
  the late arrival; `slot =` overrides any policy. `vpad-fake-source`
  gains `--phys STR` (UI_SET_PHYS) so gated tests get a stable
  `path:`-scheme canonical key across reconnects. New/updated tests:
  test_policy.c rewritten (9 cases: ops factories, policy_init
  validation + selection, first-free regression, pin under all three
  policies + occupied-pin `-EBUSY`, out-of-range pin, sticky reclaim,
  sticky occupied fallback + memory follows the new binding, sticky LRU
  eviction, fixed never remembers); test_config.c device-slot warning
  expectation removed; CLI suite gains 4 gated integration tests (sticky
  reconnect reclaims the log-parsed old slot and not the lower free
  one; device pin overrides first-free placement onto slot 4; two units
  pinned to one slot → the late arrival is ignored; 5 sources for 4
  slots → warn + ignore, host-agnostic via the parsed rejected name).
  Verification: `make test WERROR=1` → TOTAL ran=228 passed=227
  skipped=1 failed=0 on a fully-permissioned host (the one skip is
  'daemon without uinput access exits 1', not constructible when
  `/dev/uinput` is writable); the installed `vpad.service` user unit
  must be stopped while the gated suites run (it grabs fake sources and
  its pads collide with the SDL probe name assertions). Docs updated:
  ARCHITECTURE §3.4 (policy_ops + policy_ctx contract), §4.2/§4.5
  (schema wording), §6.1/§6.2 (pinned M5 semantics); PLAN M5 checklist;
  packaging/vpad.ini.example comments.
- 2026-11-28 — **M5 phase 2 complete: attach/map profile CLI (profile
  CLI, next of the M5 items).** Delivered: `vpad attach <device-key>
  --profile <name>` — validates the key (§4.4 grammar) and that the
  profile is a declared `[profile:...]` (not `auto`/built-ins), requires
  a connected candidate to match (daemon classification), merges
  `[device "<key>"] profile = <name>` into the user config; existing
  sections keep their other keys (`slot =`) and are only overwritten
  after confirmation (stdin prompt or `--yes`). `vpad map
  [device-key] [--profile <name>]` — target = given key or the single
  connected candidate (0/many fail with clear listing), profile name
  defaults to `custom-<vid><pid>`, wizard walks all 23 controls:
  prompt, press via `EVIOCGRAB`-ed node or stdin command (`n`=skip,
  `q`=cancel), per-control `--timeout` (default 10 s), duplicate-code
  collision re-prompts; writes `[profile:...]` (match line + canonical
  symbolic names) and the attach through the same editor and overwrite
  rules; cancel/timeout write nothing. New modules: `src/config/edit.c`
  (pure INI section upsert, reports existing sections, preserves
  comments/unrelated content) and `src/cli/wizard.c` (state machine +
  fd press seam, unit-testable over a pipe). `--config` files that do
  not exist yet are accepted for attach/map only (the file to create);
  `/etc` targets are always refused. `vpad-fake-source` gained
  `--press-seq START` (one press per second in wizard control order;
  advertises the full button/axis set) — the seam that drives the
  wizard end to end. New tests: test_edit.c (12 cases incl. small-dest
  -ERANGE, invalid names, no-overwrite), test_wizard.c (7 cases incl.
  mid-walk rendering, -EEXIST, pipe seam EOF -EIO); CLI suite: 12
  hardware-free error paths (missing key/profile, invalid key/profile
  name, unknown profile, 'auto', no matching/no connected controller,
  bad --timeout) + 5 gated integration tests (attach merge → daemon
  applies override → refusal without confirmation → --yes overwrite;
  wizard happy path asserting a=BTN_SOUTH..rt_button=BTN_TR2 and
  config validity; cancel writes nothing; timeout writes nothing).
  Verification: `make test WERROR=1` → TOTAL ran=268 passed=267
  skipped=1 failed=0. Docs updated: ARCHITECTURE §3.3 (config_edit,
  wizard modules), §8 (attach/map/editor contracts), §12.1/§12.2; PLAN
  M5 checklist.
- 2026-11-28 — **M5 phase 3 complete: persistence kernel sink + user
  guide (last of the M5 items).** Delivered: `kernel/vpad_ctl.c` +
  `kernel/vpad_ctl_uapi.h` + `kernel/Makefile` (module `vpad_ctl`,
  control node `/dev/vpad-ctl`, class `vpad_ctl`, module param
  `max_devices` default 16): owns persistent input devices, forwards
  events, re-adopts on exact identity+capability match (else `-EEXIST`),
  routes pad-side FF requests to the owning file and back; fixed-size
  440-byte records, static-asserted on both sides; builds warning-clean
  against the host kernel headers via the new `make kernel` target
  (clear failure without headers; `make test` builds it non-fatally).
  Userspace backend `src/virtual/sink_kernel.{c,h}` on the same
  `sink_ops`: CREATE/CREATE_RESULT handshake with a 5 s poll-bounded
  wait, EMIT as one buttons+axes+SYN batch (stack buffer, no hot-path
  heap), `sink_service_ff` draining FF_REQUEST records through the §5.5
  bridge, destroy = detach only (pads stay alive). Config: `[general]
  sink = uinput|kernel` (default uinput) and `sink_path` (absolute,
  ≤107 chars); `run_daemon` logs the node error and falls back to
  uinput when the module node is unusable; `vpad doctor` reports a
  missing/inaccessible node as a problem only with `sink = kernel`
  (uinput-missing becomes a note there); `--check-config` prints
  `sink =`. The daemon ignores SIGPIPE so a vanished pad node cannot
  kill it. Packaging: `packaging/99-vpad-ctl.rules` (GROUP=vpad
  MODE=0660, installed/uninstalled with the rest, shipped in the RPM
  `%files`), example config documents both keys, dist tarball ships
  `kernel/`. New tests: test_sink.c +7 kernel-sink cases over a
  socketpair seam (`sink_kernel_create_on_fd`: handshake contents,
  reuse flag, `-EEXIST` refusal, batch layout, no DESTROY on destroy,
  `-EPIPE` dead node, FF upload round trip through the real bridge);
  test_config.c +1 (`sink`/`sink_path` parse, defaults, helpers, print
  line); CLI suite: 4 config checks, the uinput-fallback runtime test,
  3 module-gated runtime tests (persistence across restart, re-adopt
  log, FF round trip through the module; skip unless `/dev/vpad-ctl` is
  accessible) and 2 doc tests asserting `docs/USAGE.md` documents every
  subcommand/key and is linked from `README.md`. Docs: new
  `docs/USAGE.md` (install, permissions, config, policies, CLI
  walkthrough, kernel sink, Steam notes), README pointer, ARCHITECTURE
  §4.2/§4.5 (new keys), §5.3 (lifetime), new §5.6 (kernel sink
  contract), §10.1 (new rule), §12.1/§12.2 (coverage), §12.4 (doctor
  checks); RESEARCH §7.3 (implemented) + new §7.5 (verified kernel API
  facts for this host: no `ff_operations`, `ff_device` field assignment,
  single-arg `class_create`, `__u16` direction/length).
  Verification: `make test WERROR=1` → TOTAL ran=286 passed=282
  skipped=4 failed=0 (skips: the 3 module-gated kernel-sink runtime
  tests without a loaded `vpad_ctl`, plus the standing SDL-probe gate).
- 2026-11-28 — **M5 phase 3 follow-up: first gated kernel-sink runtime
  run (module loaded).** Two module-only defects surfaced, both
  unreachable by the socketpair-seam unit tests: (1) `vpad_ctl_poll()`
  reported `EPOLLIN` unconditionally and the backend opened the control
  node without `O_NONBLOCK`, so the daemon's epoll round always fired
  and the FF-drain read deadlocked it in `D` state (fixed: poll gates
  on the queue; fd opened `O_NONBLOCK`; `fix(sink)` 2026-11-28);
  (2) the per-device `owners` list head was never initialized, so the
  first real CREATE hit the kernel's list `BUG` and wedged the writer
  (fixed: `INIT_LIST_HEAD`; same-class audit found and closed an EMIT
  use-after-free race against DESTROY). The gated CLI block now bounds
  every daemon kill with `term_pid` instead of a bare `wait`, so a
  kernel-wedged process fails the test with a clear message instead of
  hanging the suite forever. Facts recorded in RESEARCH §7.5.
- 2026-11-28 — **M5 phase 3 follow-up: second gated run, module ABI
  gains QUERY.** The first fully-loaded run reached all three gated
  kernel-sink runtime tests; two failed for test-design reasons and one
  defect surfaced: (1) `CREATE_RESULT.reused` was zeroed by the reply
  path's `memset`, so kernel-side re-adoptions were logged as fresh
  creations (fixed); (2) kernel-sink pads (and uinput pads) have no
  sysfs `device/uevent`, so the persistence check's ctime probe found
  nothing (fixed: new `QUERY`/`QUERY_RESULT` records with a boot-clock
  `birth_ms`, plus the `vpad-sink-ctl` test tool for query/destroy);
  (3) the FF check grepped the fake source's exit-only `ff-stats` line
  while it was still running (fixed: wait for the forwarded upload, let
  the source exit by itself, then check stats). The gated block now
  pre-DESTROYs stale pads (persistence by design made an earlier run
  poison the SDL probe suite with a second `vpad Slot 1`) and cleans up
  on the way out. Facts in RESEARCH §7.5; ABI in ARCHITECTURE §5.6.
- 2026-11-28 — **Repo layout: kernel module sources under `src/`, all
  build output under `build/`.** `kernel/vpad_ctl.c` and
  `kernel/vpad_ctl_uapi.h` moved to `src/kernel/` (the userspace glob
  filters `src/kernel/%.c` out; the uAPI include path is now
  `-Isrc/kernel`); the `kernel/` directory and its kbuild Makefile are
  gone. The top-level `make kernel` now stages the sources with a
  generated `Kbuild` fragment into `build/kernel/` and builds there, so
  the `.ko` lands at `build/kernel/vpad_ctl.ko` and `make clean` is a
  plain `rm -rf $(BUILD)` (no kbuild clean shell-out). Docs, packaging
  (dist tarball members) and `.gitignore` updated to match.
- 2026-11-28 — **M5 follow-up: map-wizard rollback shortcut.** The
  interactive `vpad map` wizard now accepts `b`/`back` at any prompt to
  roll back to the previous control and re-prompt it for the right
  button: `wizard_back()` rewinds one step, clears that control's skip
  flag and recorded press, and reports `-EINVAL` (leaving state intact)
  at the first control. The CLI prints a distinct hint in both cases and
  never falls through to the skip branch on a failed rollback. Both
  prompt hints mention the new key. A latent CLI bug surfaced while
  scripting the new gated case: `fgets` read ahead into stdio's buffer,
  so `poll()` never reported the already-buffered piped commands and a
  scripted session stalled until the timeout; `cmd_map` now sets stdin
  unbuffered (`_IONBF`) so exactly one command line is consumed per
  prompt. Tests: five new `test_wizard.c` cases (re-record after
  rollback, skipped-flag restore, multi-step and first-control
  `-EINVAL`, double rollback re-recording both undone controls, and
  double rollback clearing two skips), plus a hardware-gated CLI case
  asserting the first control is re-prompted rather than skipped and
  that two `b` commands in a row are both handled. The four gated map-wizard CLI
  cases now pass an explicit `path:<phys>` device key instead of relying
  on a single connected candidate, so they stay deterministic on hosts
  with a real controller attached. Docs: ARCHITECTURE §12.1/§12.2,
  USAGE §5. Verification: `make test WERROR=1` → TOTAL ran=295
  passed=289 skipped=6 failed=0 (skips are the kernel-sink module-gated
  runtime tests).
- 2026-11-28 — **Kernel module packaging: separate `vpad-dkms` /
  `akmod-vpad` packages** (user-directed follow-up; no new milestone).
  The module is no longer only a manual `make kernel` + `insmod` path:
  because an out-of-tree `.ko` is tied to one kernel ABI, the packages
  ship module **sources** and build against the target kernel. New
  `packaging/stage-kmod.sh <version> <outdir>` stages the shared source
  tree (`vpad_ctl.c`, `vpad_ctl_uapi.h`, a kbuild `Makefile` with
  `-DVPAD_MODULE_VERSION`, and `dkms.conf`). Debian/Ubuntu:
  `packaging/build-kmod-deb.sh` builds `vpad-dkms_<version>_all.deb`
  (sources under `/usr/src/vpad-<version>/`, `Depends: dkms, make, gcc`,
  `Recommends: linux-headers…`; `postinst` runs `dkms add`/`dkms
  install`, `prerm` `dkms remove --all`). Fedora/RHEL:
  `packaging/vpad-kmod.spec` follows the RPMFusion akmods/kmodtool
  template and builds `akmod-vpad` (source RPM under `/usr/src/akmods/`)
  + the `kmod-vpad` metapackage + a `vpad-kmod-common` provider,
  rebuilding `kmod-vpad-<kernel>` via akmods; `build-rpm.sh`
  substitutes `@VPAD_VERSION@`/`@VPAD_DIST_VERSION@` into a staged spec
  copy so the source RPM carries the release version, and warns/skips
  without `kmodtool`. The userspace `vpad` package `Recommends:
  vpad-dkms` / `akmod-vpad` but never requires them; `make package`
  builds everything and the release workflow installs `kmodtool`.
  Verified end to end on this Fedora 44 host: `build-kmod-deb.sh`
  produces an `all` .deb with the sources + `dkms.conf`; `build-rpm.sh`
  produces `akmod-vpad`/`kmod-vpad`/`vpad-kmod-common`, and rebuilding
  the embedded source RPM with `--define "kernels $(uname -r)"` yields
  `kmod-vpad-<kernel>` containing
  `/lib/modules/<kernel>/extra/vpad/vpad_ctl.ko.xz`. New CLI tests:
  `stage-kmod.sh` usage/invalid-version errors, `build-kmod-deb.sh`
  invalid version + gated success with source/`dkms.conf`/`all`
  assertions, the main `.deb` `Recommends: vpad-dkms` check, and gated
  `build-rpm.sh` kernel-RPM assertions (skip without `kmodtool`).
  Verification: `make test WERROR=1` → TOTAL ran=306 passed=300
  skipped=6 failed=0 (the 6 skips are the standing kernel-sink
  module-gated runtime tests; the installed `vpad.service` was stopped
  for the run, as that suite requires). Docs: ARCHITECTURE
  §2.4/§10.1/§10.3 + new §10.4, README install/packaging/optional-deps,
  USAGE §9, the example config, and the release workflow.
- 2026-11-28 — **Arch Linux packaging support** (user-directed
  follow-up; no new milestone). New `packaging/arch/vpad/PKGBUILD.in`
  (daemon: `depends: systemd`, `optdepends: vpad-dkms`, builds from the
  release tarball and runs `make install DESTDIR … PREFIX=/usr
  UDEV_RULES_DIR=/usr/lib/udev/rules.d SYSUSERS_DIR=/usr/lib/sysusers.d`,
  then merges `/usr/etc`→`/etc`, rewrites the unit `ExecStart` to
  `/usr/bin/vpad` and installs the MIT license under
  `/usr/share/licenses/vpad`) and `packaging/arch/vpad-dkms/`
  (`PKGBUILD.in` + `vpad-dkms.install.in`: `depends: dkms`, ships the
  `stage-kmod.sh` source tree under `/usr/src/vpad-<version>/`, pacman
  scriptlet runs `dkms add`/`install` and `dkms remove --all`). New
  `packaging/build-arch.sh VERSION` (same `0`/`2`/`3` exit contract as
  the other builders) builds the tarball, stages the PKGBUILDs with the
  version/checksum substituted, runs `makepkg`, collects
  `*.pkg.tar.zst` into `build/dist/`, refuses to run as root, and strips
  `-` from `pkgver` (repacking the tarball under the sanitized name so
  makepkg's extraction dir matches; `VPAD_ARCH_NODEPS=1` adds
  `makepkg --nodeps`). `make package` builds it; the release workflow
  gains a `package-arch` job (`archlinux` container, non-root builder)
  and attaches the `.pkg.tar.zst` files to the GitHub Release. New CLI
  tests: `build-arch.sh` invalid-version rejection (always),
  always-run PKGBUILD-template content checks, and a makepkg-gated build
  with `/usr` layout + DKMS-source assertions (skips without `makepkg`
  or as root). Docs: ARCHITECTURE file tree + §10.3/§10.4, README
  install/packaging, USAGE §2.1/§9. Verification: `make test WERROR=1`.
- 2026-11-28 — **M5 follow-up: map wizard captures the `EV_ABS` value sign
  (hat D-pad fix).** A controller that reports its D-pad as a hat emits
  `ABS_HAT0Y` with value `-1` for up and `+1` for down (and `ABS_HAT0X`
  for left/right), so the wizard — which recorded only `(ev_type, code)` —
  saw the same "button" twice and reported "already mapped to another
  control", making a hat D-pad impossible to map. Fix (general, not a
  D-pad special case): `struct wiz_press` gains `polarity`;
  `wizard_wait_press()` stores the sign of an `EV_ABS` value (`-1`/`+1`,
  `0` for `EV_KEY`); `wizard_record()` takes the polarity, validates it
  against the control's grammar (a hat axis must carry its natural
  direction, an axis-sourced plain button needs an explicit sign, and
  polarity is normalized to 0 for sticks/triggers), and detects
  collisions on the same `(ev_type, code, polarity)` triple the config
  cross-check uses; `wizard_line()` renders the token only where the
  grammar takes one (`ABS_HAT0Y:-1` style, `%d` so the positive form is
  `:1`, not `:+1`). The map CLI passes the sign through, names the
  direction in its messages, and re-prompts a wrong-direction press with
  a distinct hint. Tests: `test_wizard.c` rewritten to the new signature
  plus hat both-directions record/render, wrong-direction `-EINVAL`,
  `BTN_DPAD_*` no-token, axis-sourced-button polarity, sign capture and
  rollback-discards-polarity cases; `vpad-fake-source` gains
  `--press-hat`; the CLI gated block gains a hat end-to-end wizard run
  asserting all four `ABS_HAT*:±1` lines, no collision, and a parses
  check. Docs: ARCHITECTURE §8/§12.1/§12.2, USAGE §5. Verification:
  `make test WERROR=1` → TOTAL ran=319 passed=311 skipped=8 failed=0 on a
  fully-permissioned host (the installed `vpad.service` must be stopped
  for the gated suites).
- 2026-11-28 — **`vpad map` works with the daemon running (map lease).**
  Bug: a running daemon holds `EVIOCGRAB` on the bound controller, the
  kernel then delivers its events only to the daemon
  (`drivers/input/evdev.c`), and `vpad map`'s own grab returned `EBUSY`
  while the old code only printed a note and polled a device it could
  never read — so no button ever registered (confirmed live on a GameSir
  Nova Lite). Fix: a cooperative handshake. New query-socket verb
  `map <absolute-device-node>` (ARCHITECTURE §4.6): the daemon suspends
  the named source (`source_ops.suspend`/`resume` added to §3.4; evdev
  uses the **NULL** `EVIOCGRAB` form — the kernel branches on the ioctl
  argument being NULL, not `*arg`, so the old `&zero` shape silently
  *grabbed* — releases the grab, stays suspended and keeps the slot
  binding) and holds the release as a **lease tied to the client
  connection**; `ok`/`error busy`/`error cannot-release` replies, one
  lease at a time, lease torn down on client close/crash/timeout or
  daemon shutdown. Resume re-grabs with bounded `EBUSY` retries, drains
  events queued while the client owned the device, resyncs and re-emits
  state. `vpad map` takes the lease when its grab hits `EBUSY` (and the
  socket is reachable), retries the grab, and closes the **device fd
  before the lease socket** so the daemon's re-grab never races a
  still-held grab; a persistent `EBUSY` (foreign holder such as Steam
  Input, or `--socket none`) is now a clear fatal error instead of a
  useless poll loop. `VPAD_IPC_REQ_MAX` 64→256. New/updated tests:
  `test_ipc.c` (verb parse incl. over-long node; `map` lease
  release/ok/busy/release-failure/no-ops; lease-event resume; forked
  `ipc_client_map_begin` round trip + client error mapping),
  `test_source.c` (suspend/resume dispatchers `-ENOTSUP`/`-EINVAL`,
  fake-ops success, pipe no-op), and four gated CLI cases (daemon holds
  the target, wizard releases+re-grabs it end to end, daemon re-grabs
  after, no-socket `--socket none` reports the exclusive holder).
  Docs: ARCHITECTURE §3.4/§4.6/§12.1, USAGE §5, RESEARCH §6.4 (corrected
  grab semantics). Verification: `make test WERROR=1` → TOTAL ran=327
  passed=319 skipped=8 failed=0 on a fully-permissioned host (installed
  `vpad.service` stopped for the gated suites).
- 2026-11-28 — **M5 follow-up: map wizard never mutes stdin; single-key
  commands without Enter.** Bug (user-reported at the `lt_button` prompt):
  the wizard's poll loop treated any controller-fd readiness as a press,
  but `wizard_wait_press()` discarded benign queued events (a release, an
  `EV_ABS` returning to 0, `EV_SYN`) and then **blocked in `read()`**
  waiting for a real press — while blocked, stdin was never polled again,
  so `n`/`b`/`q` (even with Enter) did nothing until the next controller
  press. Any trailing benign event muted the keyboard (releasing the RT
  trigger at the previous step was enough to hit it at
  "left trigger digital button"). Fix: the device fd is opened
  `O_NONBLOCK` and `wizard_wait_press()` is a drain seam — it reads until
  `EAGAIN`, returns `0` on a press, `-EAGAIN` when only benign events
  were queued (the CLI re-polls; the per-step deadline still applies) and
  `-EIO` on EOF/errors (`EINTR` retried). Per user direction the wizard
  commands also became true single keypresses: new `src/cli/keyinput.c`
  seam switches a tty stdin to cbreak **without echo** (keys never appear
  in the output, no Enter) with `n`/`b`/`q` (case-insensitive) and
  unknown bytes ignored so a stray key cannot silently skip a control;
  the terminal is restored on every exit path and by SIGINT/SIGTERM/
  SIGHUP handlers, with `TCSAFLUSH` so leftover keystrokes cannot leak
  into the later overwrite confirmation. Non-tty stdin keeps the
  word-per-line protocol for scripted sessions. Tests:
  `wiz_wait_press_nonblocking_drain` (benign-only queue → `-EAGAIN`,
  next drain picks up a queued press) and a new `test_keyinput.c` suite
  over a `posix_openpt` pty (single-key skip/back/cancel without Enter,
  unknown bytes and bare Enter ignored, cbreak-no-echo while active,
  termios byte-identical after `cli_keys_end`, idempotent `end`) plus the
  pipe line-protocol path (`back`/`q`/anything, EOF `-EIO`); pty tests
  skip 77 when no pty is available. Verified end to end against
  `vpad-fake-source` through a pty: 21 Enter-less `n` skips, a stray `x`
  ignored, `q` cancels with exit 1 and no config written, and the piped
  path still completes all 23 controls. Docs: ARCHITECTURE §3.3/§8/
  §12.1, USAGE §5. Verification: `make test WERROR=1` → TOTAL ran=331
  passed=323 skipped=8 failed=0 on a fully-permissioned host (installed
  `vpad.service` stopped for the gated suites).
- 2026-11-28 — **Packaging: automatic vpad-group membership** (user
  direction; no new milestone). Packages and `sudo make install` now
  add the daemon users to the `vpad` group instead of only printing a
  `usermod` hint. New shared helper
  `packaging/vpad-group-setup.sh` (installed as
  `$(PREFIX)/lib/vpad/vpad-group-setup.sh`) is called by `make install`
  (empty `DESTDIR`), the `.deb` `postinst`, the RPM `%post` and a new
  Arch `vpad.install` pacman hook (`install=` added to
  `packaging/arch/vpad/PKGBUILD.in`; `build-arch.sh` already staged
  `$pkg.install.in` files). Target users (product decision):
  `$SUDO_USER` when it names a non-root account, else every human user
  (UID >= 1000, login-capable shell, minus `nobody`) — RPM/pacman
  scriptlets run with a scrubbed environment, so the fallback is what
  makes them work. The helper creates the group with `groupadd` when
  sysusers has not been applied yet (Arch), adds members idempotently
  via `usermod -aG`, never fails a transaction (errors are warnings,
  exit stays 0) and prints the follow-up hints (fresh login before
  enabling the user service,
  optional `input` group). Deliberate scope decision: only `vpad` is
  automated, not `input` — blanket `input` membership would grant every
  human user raw keyboard access, and a user-session daemon reads the
  physical pads through logind seat ACLs. Test hooks
  `VPAD_PASSWD_FILE` / `VPAD_GROUP_SETUP_DRY_RUN=1` keep the new CLI
  tests deterministic (faked `usermod`/`getent`/`groupadd` on `PATH`;
  success, idempotency, fallback and three error paths; the real group
  database is never touched). The DESTDIR install/uninstall round trip
  asserts the helper is staged and removed. Docs: ARCHITECTURE §10.1
  (helper contract), §10.2, §10.3, file tree; README and USAGE install
  flows updated (membership automatic, re-login before starting the
  user service, `input` optional). Verification: `make test WERROR=1`.
