# vpad Research

This document records the research that drives the project. It is the preferred
source of truth for Linux input behavior, Cemu, PCSX2, Steam, udev, uinput and
related interfaces. When this document is silent or contradictory, consult the
upstream sources listed at the end and then update this file.

## 1. Goal and constraints

The project provides persistent virtual gamepads on Linux so that games and
emulators always see a controller in a predictable slot, independent of which
physical controller is connected.

Requirements captured so far:

- Default to **one** persistent virtual controller (Slot 1).
- Allow more slots through configuration; all virtual pads must present the
  **Xbox 360** layout.
- Bind physical controllers with a **first-come-first-served** policy initially,
  but keep the policy modular so sticky/fixed policies can be added later.
- Provide an `.ini` configuration file whose path can be overridden by an
  environment variable.
- Support per-controller mapping from physical buttons/axes to virtual Xbox 360
  controls.
- Target both ordinary desktop Linux and SteamOS/Steam Deck.
- Implement in C and build with **GCC 12 or newer** and `make`.

## 2. Linux input stack summary

Linux gamepads normally appear through two interfaces:

- `/dev/input/event*` — evdev. Rich capabilities, force feedback, used by SDL
  and most modern applications.
- `/dev/input/js*` — legacy joystick API. Still used by some software.

Most applications use SDL. SDL3 uses hidapi for some popular controllers
(DualShock/DualSense, Switch Pro, Steam controllers) and evdev for others. SDL
Gamepad is a mapping layer on top of SDL Joystick; a device must have a mapping
in SDL's controller database to be reported as a gamepad.

Application-visible APIs:

- `SDL_Joystick` — raw device axes/buttons, little normalization.
- `SDL_Gamepad` (SDL3; `SDL_GameController` in SDL2) — standardized Xbox-like
  button/axis names based on the SDL mapping database.

A system-wide virtual gamepad must therefore appear as a normal evdev device
with a GUID that SDL can map. A userspace `uinput` device can do this.

References:

- <https://wiki.archlinux.org/title/Gamepad>
- <https://wiki.libsdl.org/SDL3/README-linux>
- <https://docs.kernel.org/input/uinput.html>

## 3. Cemu: what "SDL Controller" is

Cemu's **SDLController** is not a kernel driver and not a Cemu-specific device
protocol. It is Cemu's input backend implemented with **SDL3's `SDL_Gamepad`
API**. Cemu does not parse evdev directly; SDL does.

Relevant source:

- <https://github.com/cemu-project/Cemu/blob/main/src/input/api/SDL/SDLControllerProvider.cpp>
- <https://github.com/cemu-project/Cemu/blob/main/src/input/api/SDL/SDLController.cpp>

### 3.1 Device enumeration

`SDLControllerProvider::get_controllers()`:

- calls `SDL_GetGamepads()` (SDL's list of mapped gamepads, not raw joysticks);
- groups devices by `SDL_GUID`;
- creates one Cemu controller per device, passing the GUID and a per-GUID
  ordinal (`guid_index`);
- uses the SDL gamepad name when available.

The Cemu-side identity is:

```text
<guid_index>_<SDL_GUID_string>
```

`SDLController::connect()` re-enumerates, finds the Nth gamepad with the stored
GUID, and opens it with `SDL_OpenGamepad()`.

Consequences:

- A virtual pad must be recognized by SDL as a **gamepad**; otherwise Cemu will
  not list it.
- If several virtual pads share the same GUID, Cemu distinguishes them only by
  enumeration order.
- If virtual pads are destroyed/recreated individually, the ordinal can shift.
  Keep all configured virtual pads alive and create them in slot order.

### 3.2 Buttons, axes, rumble and motion

Cemu reads standardized SDL gamepad buttons and axes. It uses:

- `SDL_RumbleGamepad()` for rumble, which reaches Linux as force feedback on the
  underlying evdev device;
- `SDL_GamepadHasSensor()`, `SDL_SetGamepadSensorEnabled()` and
  `SDL_EVENT_GAMEPAD_SENSOR_UPDATE` for accelerometer/gyro;
- `SDL_GetGamepadGUIDForID()` and `SDL_GetGamepadNameForID()` for identity/name.

A plain `uinput` Xbox 360 pad has no motion sensors. Cemu's motion option will be
unavailable for it.

### 3.3 DSU Client

Cemu also supports a **DSU Client** API (Cemuhook's UDP motion protocol). It is
commonly used to supply motion while buttons come from another API. Cemu can
attach multiple controller entries to one emulated controller, so a virtual SDL
pad plus a DSU motion source is a viable future design.

Reference:

- <https://cemu.cfw.guide/controller-configuration>
- <https://wiki.cemu.info/wiki/Motion_controls>

### 3.4 Implications for vpad

- Emulate a standard Xbox 360 pad so SDL has a mapping.
- Use a unique name and version per slot so each virtual pad has a unique SDL
  GUID where possible.
- Keep the virtual pads present before Cemu starts.
- Bridge force feedback if rumble is required.
- Defer motion to a DSU server or a `uhid` DS4/Switch Pro backend.

## 4. PCSX2

PCSX2's Linux input source uses SDL3. Relevant source:

- <https://github.com/PCSX2/pcsx2/blob/master/pcsx2/Input/SDLInputSource.cpp>
- <https://pcsx2.net/docs/configuration/controllers>

Behavior observed:

- initializes `SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD | SDL_INIT_HAPTIC`;
- opens gamepads with `SDL_OpenGamepad()` and raw joysticks with
  `SDL_OpenJoystick()`;
- assigns an internal `player_id` per controller and may fall back to a free ID;
- persists device references as `SDL-<player_id>`;
- supports automatic mapping through SDL gamepad bindings, including vibration;
- uses SDL haptic/force feedback for rumble.

PCSX2's documentation recommends SDL on Linux. It also documents a "Steam Input
Hijacking" issue: Steam Input can send desktop keyboard/mouse bindings or create
an extra emulated controller, causing unexpected input.

Consequences:

- Persistent virtual pads with stable enumeration order keep saved `SDL-N`
  bindings valid.
- Virtual pads should look like standard gamepads so automatic mapping works.
- Steam Input should be disabled per-game for PCSX2 or the desktop layout should
  be a pass-through gamepad layout.

## 5. Steam and Proton

Steam is a launcher/overlay/input layer, not a gamepad API. Relevant docs:

- <https://wiki.archlinux.org/title/Steam#Steam_Input>
- <https://partner.steamgames.com/doc/features/steam_controller/steam_input_gamepad_emulation_bestpractices>

### 5.1 Default behavior

By default, Steam leaves controllers alone. Games see the kernel evdev/joystick
devices directly through SDL, Wine/Proton, or another API.

### 5.2 Steam Input

When Steam Input is enabled for a controller type, Steam can expose:

- a **Steam virtual controller** for games using the Steam Input API;
- an **emulated Xbox 360 pad** (evdev/joystick) for legacy games;
- the original controller's evdev device as passthrough.

Steam's virtual gamepad uses VID/PID `0x28de:0x11ff`. On Linux/macOS, Steam
Input's emulated controller is provided by a driver/virtual device.

### 5.3 Double virtualization

If vpad presents an Xbox 360 controller and Steam Input is enabled for Xbox
controllers, Steam may create a *second* virtual Xbox 360 pad from it. Legacy
games may see both devices, which can cause:

- double input;
- the wrong device taking XInput slot 0;
- Cemu/PCSX2 listing both `vpad Slot N` and `Steam Virtual Gamepad`;
- Steam desktop keyboard/mouse emulation outside a game.

This is not a defect that the daemon can fix by itself. It is a Steam
configuration choice.

### 5.4 Recommended Steam configurations

| Use case | Setting | Outcome |
| --- | --- | --- |
| Cemu/PCSX2 outside Steam | Disable Steam Input for Xbox controllers, or disable per-game | Only the vpad is visible |
| Non-Steam game added to Steam | Per-game "Disable Steam Input" | vpad passes through |
| Steam legacy/XInput game | Per-game "Disable Steam Input" | vpad is the Xbox 360 pad |
| Steam Input API-only game | Per-game "Enable Steam Input" | Steam creates its virtual controller; the game reads actions |
| User wants Steam remapping | Enable Steam Input and use the Gamepad desktop template | Two pads exist; select the vpad in emulators |

Additional recommendation: set Steam's Desktop Layout to the **Gamepad**
template, or disable the desktop configuration, so Steam does not send
keyboard/mouse input when no game is focused.

### 5.5 Proton

Proton/Wine uses SDL for XInput/DirectInput emulation. A standard Xbox 360
virtual evdev pad should appear as an XInput device. Test both native and Proton
games.

### 5.6 Daemon responsibilities

- Ignore Steam virtual pads (`28de:11ff`) when enumerating physical sources.
- Ignore the daemon's own virtual pads to avoid feedback loops.
- Provide a `vpad doctor` diagnostic that detects Steam virtual pads and prints
  configuration guidance.
- Do not edit Steam's undocumented configuration files automatically.

## 6. SDL GUIDs and mapping

SDL3's Linux GUID is built from:

- bus type;
- a CRC16 of the device name (when a product name is available);
- vendor ID;
- product ID;
- version;
- driver-specific trailing bytes.

The Linux joystick driver calls approximately:

```c
SDL_CreateJoystickGUID(inpid.bustype, inpid.vendor, inpid.product,
                       inpid.version, NULL, product_string, 0, 0);
```

Mapping lookup tries:

1. exact GUID including name CRC and version;
2. without name CRC;
3. without version;
4. without both.

Therefore an Xbox 360 device with the standard `045e:028e` IDs and a custom name
can still use the standard Xbox 360 mapping, while its GUID differs from other
virtual pads because of the name CRC and/or version.

### 6.1 Recommended virtual identity

- `bus = BUS_USB`
- `vendor = 0x045e`
- `product = 0x028e`
- `version = 0x0114 + slot_index`
- `name = "vpad Slot N"`
- `phys = "vpad/slotN"`

Do **not** offset the product ID unless a custom SDL mapping database is shipped;
unknown product IDs may no longer be recognized as Xbox 360 gamepads. Version
and name offsets preserve compatibility.

### 6.2 udev classification

SDL detects joysticks through udev. The device node should have
`ID_INPUT_JOYSTICK=1`. Most `uinput` devices are classified automatically from
their evdev capabilities, but some udev versions require a rule:

```udev
SUBSYSTEM=="input", ENV{ID_INPUT_JOYSTICK}!="1", \
  ATTRS{name}=="vpad Slot *", ENV{ID_INPUT_JOYSTICK}="1"
```

Reference:

- <https://wiki.libsdl.org/SDL3/README-linux>
- <https://discourse.libsdl.org/t/uinput-controller/27972>

### 6.3 uinput creation facts

Used by `src/virtual/sink_uinput.c`. Sources: `include/uapi/linux/uinput.h`, the
kernel uinput documentation and the host checks noted below.

- `/dev/uinput` requires write access for setup ioctls and event
  injection. The fd must be opened `O_RDWR` to *also* read the
  `EV_UINPUT` control events back: the uinput fops provide `.read` on
  the same fd, but the VFS rejects `read()` on an `O_WRONLY` fd
  (`EBADF`). This corrects the earlier claim here (kernel-docs
  example and `fftest` use `O_WRONLY`): that is true only because those tools
  never read the fd.
- Host check (2026-11-20, Fedora): the node is `crw------- root root`,
  unprivileged open fails with `EACCES`; vpad must then log a fatal,
  actionable error naming the node and exit non-zero.
- Host check: setup ioctls issued against a non-uinput node (e.g.
  `/dev/null`) fail with `ENOTTY` ("Inappropriate ioctl for device").
- Creation order used: `UI_SET_EVBIT`/`UI_SET_KEYBIT`/`UI_SET_ABSBIT`/
  `UI_SET_FFBIT`, then `UI_DEV_SETUP` (name, id, `ff_effects_max`),
  `UI_ABS_SETUP` per axis, then `UI_DEV_CREATE`. `UI_SET_PHYS` takes as
  its third argument a pointer to a NUL-terminated string (uapi header).
- The evdev node `/dev/input/eventN` appears asynchronously via udev
  after `UI_DEV_CREATE` (and disappears asynchronously after
  `UI_DEV_DESTROY`). Tooling must locate it by name (`EVIOCGNAME`), not
  by assuming an index.
- Host check (2026-11-20, Fedora): the node is created first by
  devtmpfs with the kernel's default permissions and only afterwards
  does udevd apply the `input` group and mode `0660`. Opening the node
  in the window between device registration and udev processing fails
  with `EACCES` (verified: the daemon hit this on every pad it had
  just created). A short bounded retry on `EACCES` after an add event
  is therefore required for reliable binding.
- An evdev client only observes injected events written after its
  `open()`; before that, button state reads as 0 via `EVIOCGKEY` and
  axis state reads from the `UI_ABS_SETUP` values. (Assumption from the
  evdev core; `tests/test_sink.c` opens the node before emitting and
  verifies the read-back wherever `/dev/uinput` is usable.)
- Host check (2026-11-20, Fedora, kernel 7.3.3-200.fc44):
  `UI_SET_KEYBIT`/`UI_SET_ABSBIT` do **not** imply the `EV_KEY`/`EV_ABS`
  bits in the device evbit. A device created without
  `UI_SET_EVBIT(EV_KEY)`/`UI_SET_EVBIT(EV_ABS)` registers fine but
  reports an empty `EVIOCGBIT(0)` mask and empty key/abs bitmaps, so
  capability-based classifiers see no joystick. Creation must set the
  evbits explicitly (`src/virtual/sink_uinput.c` always did; the
  `vpad-fake-source` test tool relied on implied evbits and was
  fixed).
- After `UI_DEV_DESTROY`, evdev fds opened for that device fail with
  `ENODEV`. (Assumption; verified by the gated `tests/test_sink.c`
  integration test.)
- Writing a trailing `EV_SYN`/`SYN_REPORT` record with the batch to the
  uinput fd yields exactly one sync frame on evdev consumers (standard
  uinput usage per the kernel docs example).

### 6.4 evdev source handling facts

Used by `src/physical/source_evdev.c` and `src/physical/hotplug.c`. Sources:
`include/uapi/linux/input.h`, the kernel `Documentation/input/input.rst`
(evdev interface) description and the host checks noted below.

- Identity and capabilities come from one open fd: `EVIOCGNAME`,
  `EVIOCGID` (fills `struct input_id` with bustype/vendor/product/
  version), `EVIOCGPHYS`, `EVIOCGUNIQ` (both optional: absent strings
  are not an error) and `EVIOCGBIT(type, size)` bitmaps per event
  type. Success conventions matter (upstream `drivers/input/evdev.c`,
  re-read 2026-11-20 and reproduced on the host): `EVIOCGID` and
  `EVIOCGABS(code)` return **0**, not the size of the struct they
  fill; `EVIOCGNAME/PHYS/UNIQ` return the string length; `EVIOCGBIT`
  returns `min(BITS_TO_LONGS(type_MAX)*sizeof(long), size)` bytes —
  e.g. 8 for `EV_ABS`/`EV_FF` even when a larger buffer is requested.
  Failure must be tested with `< 0`; comparing a query's return value
  against a struct/buffer size silently rejects real devices (this
  exact bug made the daemon skip every physical source when the
  uinput-gated integration tests first ran). On a non-evdev fd all of
  these fail with `ENOTTY` (host check on `/dev/null`, 2026-11-20),
  which is how "not an evdev device" is detected. Beware: a stale
  `errno` from an earlier failed call can make such a false rejection
  look like a different error (it showed `EACCES` while the real
  cause was the return-value comparison).
- `EVIOCSCLOCKID(CLOCK_MONOTONIC)` switches event timestamps to the
  monotonic clock; treat failure as non-fatal (debug), since the fd may
  not support it and the timestamp is not used for forwarding decisions.
- `EVIOCGRAB` is one-owner-per-device: while a client holds the grab,
  the kernel delivers that device's events **only to that client**
  (`evdev_events()`: `grab` set → `evdev_pass_values(grab)`, else every
  client on `client_list`), so any other reader receives nothing. A
  second grab fails with `EBUSY`. The kernel branches on the ioctl
  argument being **NULL**, not on `*arg` (`evdev_do_ioctl`: `if (p)
  evdev_grab(...) else evdev_ungrab(...)`), so a release must pass a
  NULL pointer — `ioctl(fd, EVIOCGRAB, &zero)` is a *grab*, not a
  release. Closing the fd also releases the grab. There is no separate
  release ioctl. `grab_failed = continue` therefore skips exclusivity
  only; it cannot recover events once another client has grabbed the
  device. vpad uses the NULL form to implement the `vpad map` lease
  (`source_ops.suspend`, §6.4 marker) without closing the fd.
  (Verified against `drivers/input/evdev.c`, 2026-11-28.)
- `EVIOCGKEY` returns one packed bitmap of current key/button states
  (nonzero = pressed, including `BTN_*`); `EVIOCGABS(code)` returns
  `struct input_absinfo` whose `value` field is the current axis value.
  These are the only reliable way to rebuild state after `SYN_DROPPED`:
  the kernel inserts `SYN_DROPPED`, all events up to the following
  `SYN_REPORT` are stale and must be discarded, then the ioctls above
  resupply the current state (kernel evdev description).
- A read on an evdev fd of a disconnected device fails with `ENODEV`.
  On a closed pipe (the unit-test fake fd) the same condition appears
  as a 0-byte read, which the backend maps to `-ENODEV` too.
- Joystick classification: udev's `input_id` keys `ID_INPUT_JOYSTICK`
  off capability bits, notably the gamepad button range
  `BTN_JOYSTICK..BTN_THUMBR` (0x120..0x13c, covering `BTN_SOUTH` and
  friends) and the X/Y axes plus start/select-style buttons. vpad's
  pure classification rule in `source_evdev_has_joystick_bits` mirrors
  this so it works without libudev.
  Reference: systemd `src/udev/udev-builtin-input_id.c`.
- Node lifecycle is asynchronous: udev/mdev creates and removes
  `/dev/input/eventN` after the kernel registers/unregisters the device.
  An inotify watch of the directory therefore sees `IN_CREATE`/`IN_DELETE`
  slightly after (un)registration, and a failed open right after
  `IN_CREATE` is expected (device may already be gone) — log and retry
  on the next event. A udev monitor (libudev, filtered to the input
  subsystem) is the richer alternative and is used when built with
  `VPAD_HAVE_UDEV`; the inotify fallback is always compiled in.
- Host check (2026-11-20, Fedora): `/dev/input/event*` nodes are
  `crw-rw---- root input`; group membership is the documented access
  path (AGENTS.md: no root for normal operation).
- The evdev code spaces overlap: `ABS_X` (0x00) and `KEY_*` codes
  0x00/0x01 exist; a mapping table keyed on the code alone can confuse
  a keyboard key with an axis. The mapping lookup key is
  `(event type, code)`.
- Steam's virtual gamepad identity (`28de:11ff`) is from §5.2; own pads
  are recognized by the `vpad Slot ` name prefix from §6.2.

### 6.5 Identity and symbolic code name facts

Used by `src/virtual/identity.c`, `src/config/config.c` and `src/physical/mapping.c`.

- Kernel code aliases (host check 2026-11-20,
  `/usr/include/linux/input-event-codes.h`): `BTN_A`/`BTN_B`/`BTN_X`/`BTN_Y`
  are not distinct codes — they are defined as `BTN_SOUTH`/`BTN_EAST`/
  `BTN_NORTH`/`BTN_WEST` (0x130..0x133). Therefore config name lookup
  resolves the aliases to one code at parse time and the runtime tables
  need no alias rows. `BTN_TL2`/`BTN_TR2` (0x138/0x139) are distinct
  digital shoulder codes, not aliases of `BTN_TL`/`BTN_TR`.
  `BTN_DPAD_*` are distinct gamepad-class button codes (0x220..0x223) —
  digital d-pad buttons — and `ABS_HAT0X`/`ABS_HAT0Y` are axis codes
  (0x10/0x11).
- Plain evdev exposes no USB serial string: `EVIOCGUNIQ` returns the
  driver-provided unique id (typically a Bluetooth MAC), not
  `ID_SERIAL_SHORT`. The serial is udev/sysfs data (`/sys/.../serial`).
  Decision: the `serial:` identity scheme is parsed and documented for
  forward compatibility but never matches on the evdev-only path. This
  is a documented limitation, not an oversight; wiring a udev-backed
  identity source would lift it (future work).
- Verified 2026-11-20 (previously an assumption): the `EVIOCG*` /
  `EVIOCGBIT` query ioctls succeed on an `O_RDONLY` evdev fd; only
  `EVIOCGRAB` and writing events need more. Checked directly against
  the host's `root:input 0660` `/dev/input/event*` nodes from a
  process in the `input` group (`O_RDONLY` open + `EVIOCGNAME` +
  `EVIOCGID` all succeeded). The gated CLI integration tests
  (uinput-created nodes) exercise the same read-only discover path.
- evdev string identity sources are optional per device: `EVIOCGPHYS`
  and `EVIOCGUNIQ` commonly return nothing for USB controllers and for
  uinput-created devices. Identity matching therefore treats an absent
  string as "never matches" rather than matching an empty pattern, and
  a device with no uniq, no phys and `0000:0000` VID/PID has no
  canonical key at all (`identity_build_canonical` → `-ENODATA`).

### 6.6 AF_UNIX query-socket facts

Used by `src/control/ipc.c` (docs/ARCHITECTURE.md §4.6). Host checks on this
machine (kernel 7.3.3, tmpfs under `/tmp`), 2026-11-20:

- `connect()` to an existing but dead socket endpoint (a socket file
  left behind by a crashed listener) returns `ECONNREFUSED`; the same
  error is returned when the path exists as a **regular file**; a
  missing path gives `ENOENT`. Stale-socket detection therefore only
  needs "connect refused/failed → dead → unlink and rebind".
- A successful probe `connect()` against a live listener queues a
  pending connection that a later `accept()` may still deliver as an
  already-closed ghost. The daemon's serve path treats a zero-byte
  connection as a no-op, so liveness probes are safe.
- Host quirk observed here: `fchmod()` on a bound socket fd changed the
  mode seen through the fd, while `stat()` of the path reported a
  different inode/mode (tmpfs/sandbox aliasing). `chmod()` on the path
  is consistent and is also the inode `connect()` permission checks
  use, so the daemon restricts the socket with `chmod(path, 0600)`.
- `sun_path` holds 108 bytes including the NUL, so vpad rejects
  socket paths longer than 107 characters at config parse time and in
  the runtime helpers (`-ENAMETOOLONG`). Abstract-namespace sockets are
  not used: the on-disk path is what `vpad list --socket` consumes and
  what stale-file handling acts on.

## 7. User-space vs kernel-space

### 7.1 User-space with uinput

`uinput` is a kernel module that lets a userspace process create input devices.
The process creates `/dev/uinput`, declares capabilities, calls
`UI_DEV_SETUP`/`UI_DEV_CREATE`, and writes `struct input_event` records.

Advantages:

- Reuses existing kernel drivers (`xpad`, `hid-sony`, `hid-nintendo`, etc.).
- Per-device mapping and hotplug policy are easy in C.
- No DKMS, kernel headers or Secure Boot signing.
- Works on SteamOS/immutable distributions.
- Crash isolation: a daemon bug does not crash the kernel.
- Easy debugging with `evtest`, `jstest`, `sdl2-jstest`, `fftest`.
- Supports force feedback through uinput's FF callbacks.
- Can later add a `uhid` backend in the same architecture.

Disadvantages:

- Virtual devices disappear if the daemon dies.
- `/dev/uinput` requires careful permission management; it can inject arbitrary
  input.
- `EVIOCGRAB` hides only the evdev interface. `hidraw`/hidapi may still see
  physical controllers.
- Plain uinput cannot expose motion sensors, touchpads or a true HID identity.
- Force feedback requires a userspace upload/erase/play bridge.
- Requires a service and udev rules.

### 7.2 Kernel module

A kernel module can register `input_dev` instances directly or implement an
input handler that forwards physical events.

Advantages:

- Virtual devices exist from boot and persist across daemon restarts.
- Lowest latency/jitter.
- Native force-feedback core integration.
- No `/dev/uinput` permission requirement.
- Useful for kiosks/appliances/early boot.

Disadvantages:

- Still needs a policy/config component for slot assignment and mapping.
- Heterogeneous controllers require reimplementing HID drivers or mapping raw
  evdev codes in kernel space.
- DKMS, kernel headers, Secure Boot signing and kernel-update breakage.
- SteamOS/Steam Deck is hostile to out-of-tree modules.
- Kernel API churn.
- A bug can oops/panic the machine.
- Difficult configuration, debugging and CI.
- Likely GPL due to kernel symbols.
- Largely duplicates uinput.
- Does not automatically hide hidraw from userspace either.

### 7.3 Decision

Use a **userspace C daemon with uinput**. Do not implement a kernel module unless
a hard requirement for persistence/latency/early boot appears later. If
persistence becomes necessary, add a small kernel module that only owns
persistent virtual devices and accepts events from the daemon; keep policy and
mapping in userspace.

Update (2026-11-20, user-directed): persistence across daemon restarts is now a
scheduled requirement (PLAN.md M5), so the sketched small kernel sink is the
chosen shape for that milestone. It stays a narrow device-owning sink; policy,
mapping and the FF bridge remain in userspace, and uinput remains the default
backend. Implemented 2026-11-28 as `src/kernel/vpad_ctl.c` + the
`sink_kernel` backend (ARCHITECTURE §5.6).

### 7.5 Kernel-side API facts for the vpad_ctl sink

Verified by compiling `src/kernel/vpad_ctl.c` warning-clean against this
host's headers (Fedora, kernel 7.3.4-200.fc44.x86_64, 2026-11-28):

- `ff_operations` (and `ff_ops`) do **not** exist on this kernel, and
  `<linux/input/ff.h>` is not exported to modules. The FF callbacks are
  assigned field-by-field into the `ff_device` obtained from
  `input_ff_create(dev, effects_max)`: `ff_dev->upload`, `ff_dev->erase`
  and `ff_dev->playback(idev, effect_id, value)` (value != 0 starts,
  0 stops). `struct ff_effect.direction` is `__u16` and
  `effect.replay.length` is `__u16` — the uapi FF record widens them to
  `__u32` fields explicitly rather than assuming layout.
- `class_create("name")` takes a single argument on this kernel (the
  two-argument `THIS_MODULE` form is gone).
- `input_allocate_device()` + `input_register_device()` devices created
  from a module survive the process that feeds them: device ownership
  belongs to the module's lifetime, which is exactly the persistence
  property M5 requires; `input_unregister_device()` on module unload or
  explicit DESTROY is the only removal path.
- `alloc_chrdev_region()` + `cdev_add()` + `class_create()` produce the
  control node; udev materializes in `/dev` **the name passed to
  `device_create()`**, not the module or class name. Registering the
  device as `DRV_NAME` (`vpad_ctl`) therefore created `/dev/vpad_ctl`
  and the udev rule (`KERNEL=="vpad-ctl"`) never matched — host
  evidence 2026-11-28. The module creates the node as `vpad-ctl` under
  class `vpad_ctl` (hyphenated `/dev` node, underscored kernel
  identifiers, matching e.g. `loop-control`); udev then matches it on
  `SUBSYSTEM=="vpad_ctl"` (the class name) and `KERNEL=="vpad-ctl"`.
  The node defaults to `root:root 0600` until `99-vpad-ctl.rules`
  grants GROUP=vpad MODE=0660.
- A `poll()` on the control fd that reports `EPOLLIN` unconditionally
  (instead of only when the per-file queue is non-empty), combined with
  a userspace fd opened without `O_NONBLOCK`, deadlocks an
  epoll-based single-threaded reader: the first epoll round always
  fires, the read then sleeps in the module's wait queue, and the
  process becomes an unrecoverable `D`-state task (host-verified
  2026-11-28; fixed on both sides). A `wait_event_interruptible` sleep
  still presents as `D` when the process has blocked SIGINT/SIGTERM,
  and only an unblocked SIGKILL can unwind it.
- `kzalloc()` leaves `struct list_head` members NULL: the per-device
  `owners` list was only initialized nowhere but its first `list_add()`
  (the CREATE path), so the first real CREATE after loading hit the
  kernel's list-debugging `BUG` and the task holding the module died in
  `D` state inside `write()` — unrecoverable, module unload impossible,
  reboot required (host-verified 2026-11-28). Every list member of a
  zero-allocated struct needs an explicit `INIT_LIST_HEAD()`.
- A shared reply struct assembled with `memset(&res, 0, sizeof(res))` at
  a common `goto` label silently discards fields assigned on the paths
  that jump there: the module's `CREATE_RESULT.reused = 1` was set
  before `goto reply`, the memset zeroed it, and the daemon therefore
  logged a kernel-side re-adoption as a fresh creation
  (host-verified 2026-11-28; fixed by carrying the value in a local and
  setting it after the memset).
- `input_register_device()` with no parent device puts the pad under
  `/sys/devices/virtual/input/inputN` with **no `device/` child and no
  `device/uevent` file** — a `PHYS=`/ctime probe through that path
  finds nothing (uinput pads are virtual too; they lack it as well).
  Persistence checks must ask the module itself; hence the ABI's
  `QUERY`/`QUERY_RESULT` records with a stable boot-clock `birth_ms`.
- `ktime_get_boottime_ns()` (timekeeping.h) is the boot-clock name in
  the kernel headers; there is no `ktime_get_boot_ns()`.
- Holding a mutex across `input_event()` is safe (ordinary driver
  practice) and is what keeps a concurrent DESTROY from freeing the
  device under an in-flight EMIT.
- A blocking `read()` on the control fd with data pending from
  `kernel_read`-side queues (per-file list + `poll` returning
  `EPOLLIN | POLLRDNORM`) behaves like a socket stream: userspace
  `poll()` + fixed-size 440-byte record reads round-trip cleanly, which
  is what the `sink_kernel` backend's create-wait and FF drain rely on.

### 7.4 uhid as a future option

`/dev/uhid` lets userspace implement a HID transport driver. The kernel then
creates hidraw and input devices from a report descriptor. This is the right path
for:

- true DS4/DualSense or Switch Pro identity;
- motion sensors;
- touchpads/lightbars;
- applications that require hidraw.

It is significantly more work than uinput and should be a later output backend.

Reference:

- <https://docs.kernel.org/hid/uhid.html>

## 8. Physical controller identity

**USB does not guarantee a unique per-device UUID.**

A USB device has vendor ID, product ID and an optional serial-number string.
Many controllers:

- report no serial number;
- share VID/PID with clones;
- report a non-unique or fake serial.

Useful Linux/udev identity sources:

| Property | Meaning | Stability |
| --- | --- | --- |
| `uniq` | Bluetooth MAC address | Usually unique |
| `ID_SERIAL_SHORT` | USB serial string | Good when present |
| `ID_SERIAL` | Composite serial string | Good if not synthesized |
| `ID_PATH` / `ID_PATH_TAG` | Physical port path | Stable only if not moved |
| `DEVPATH` | sysfs path | Changes with topology |
| `ID_VENDOR_ID`, `ID_MODEL_ID` | VID/PID | Model-level only |
| `EVIOCGNAME` | Device name | Model-level only |

Recommended composite identity order:

1. Bluetooth MAC (`uniq`);
2. USB serial (`ID_SERIAL_SHORT` / `ID_SERIAL`);
3. physical path (`ID_PATH`);
4. VID/PID + name;
5. connection order for the current session.

Identical controllers without serial numbers cannot be distinguished reliably
across reconnects. Use the USB port path or connection order and document the
limitation.

## 9. Force feedback

Pinned from upstream sources (torvalds/linux master:
`drivers/input/misc/uinput.c`, `drivers/input/ff-core.c`,
`include/uapi/linux/uinput.h`, `include/uapi/linux/input.h`) and the
SDL3 3.2 API. Implementation: ARCHITECTURE §5.5.

uinput FF interface (`uinput.c`):

- FF handling on the pad requires `UI_SET_EVBIT(EV_FF)` +
  `UI_SET_FFBIT` and a nonzero `ff_effects_max` in `UI_DEV_SETUP`;
  `UI_DEV_CREATE` fails (`EINVAL`, with a kernel debug message) when
  `EV_FF` is set but `ff_effects_max` is 0.
- An application's `EVIOCSFF`/`EVIOCRMFF` on the pad's evdev node goes
  through ff-core into uinput's `upload`/`erase` handlers, which queue a
  readable `EV_UINPUT` event on the uinput fd (code `UI_FF_UPLOAD` /
  `UI_FF_ERASE`, value = request id). The submitting ioctl then waits on
  a completion with a **30 s timeout**
  (`wait_for_completion_timeout(…, 30 * HZ)` → `-ETIMEDOUT`): an owner
  that never answers blocks the application for up to 30 s, not
  forever. At most 16 requests are in flight
  (`UINPUT_NUM_REQUESTS = 16`).
- Servicing: `UI_BEGIN_FF_UPLOAD` (with the request id) copies the
  kernel-side effect - including its reserved `effect.id` and any
  `old` effect being replaced - into the caller's `struct
  uinput_ff_upload`; the owner sets `retval` and calls
  `UI_END_FF_UPLOAD`, which delivers it to the waiting application.
  Erase uses `struct uinput_ff_erase` (`effect_id`, `retval`) with
  `UI_BEGIN_FF_ERASE`/`UI_END_FF_ERASE`. Every successful BEGIN must be
  followed by its END or the application waits for the 30 s timeout.
- uinput rejects `FF_PERIODIC` with `FF_CUSTOM` waveform in the kernel
  (`-EINVAL` in `uinput_dev_upload_effect`): it never reaches
  userspace.
- `uinput_create_device` sets the device's `->event` handler to
  `uinput_dev_event`, which queues **every event directed at the
  device** into the fd's readable buffer - including `EV_FF` events
  written by other processes to the pad's evdev node (client writes go
  through `input_inject_event`, which routes to `->event`) and the
  `FF_GAIN`/`FF_AUTOCENTER` settings ff-core derives from
  `EVIOCSFF`-independent ioctls. So effect plays/stops appear as
  readable `EV_FF` events with `code = effect id`, `value = 1/0`.
- `uinput_read` returns `-ENODEV` once the device is destroyed; closing
  the uinput fd destroys the device and flushes outstanding requests
  with `-ENODEV`.

ff-core effect semantics (`ff-core.c`, `evdev.c`):

- Effect id reservation happens in the kernel before the upload reaches
  userspace: `EVIOCSFF` with `id = -1` (or a taken/out-of-range id)
  assigns the first free id below `ff_effects_max`; the id the
  application finally sees is whatever the owner echoes back in
  `UI_END_FF_UPLOAD`'s `effect.id`.
- Uploading a type the device does not advertise is **rejected in the
  kernel with `-EINVAL`** before reaching userspace: `input_ff_upload`
  (`ff-core.c`) checks `test_bit(effect->type, dev->ffbit)` first and
  only then calls `compat_effect`, whose sole conversion is
  `FF_RUMBLE` -> sine `FF_PERIODIC` (used when the device advertises
  `FF_PERIODIC` but not `FF_RUMBLE`; `input_ff_create` additionally
  sets `FF_RUMBLE` in `dev->ffbit` when `FF_PERIODIC` is present).
  `FF_CONSTANT`, `FF_RAMP` and condition effects are *not* converted
  to rumble. Verified on this host (6.x Fedora kernel): an
  `EVIOCSFF(FF_CONSTANT)` against a uinput pad advertising only
  `FF_RUMBLE` fails with `EINVAL`. Consequence: a pad must advertise
  every effect type it wants its userspace owner to translate, so the
  virtual pads advertise `FF_RUMBLE` **and** `FF_CONSTANT` and the
  bridge performs the constant -> rumble translation itself.
  Condition effects (`FF_SPRING`, `FF_FRICTION`, `FF_DAMPER`,
  `FF_INERTIA`) and other unadvertised types stay rejected: documented
  behavior, not an error.
- `EVIOCRMFF(id)` erases an effect; closing an evdev fd flushes every
  effect owned by that fd (`input_ff_flush`), generating erase requests
  to the owner. Writing `EV_FF { code = id, value = 1/0 }` to the
  evdev node replays/stops that effect.
- `EVIOCGBIT(EV_FF)` returns the device's ffbit mask (effect types plus
  advertised periodic waveforms), which is how source FF capabilities
  are probed.

SDL3 (3.2 API; names re-verified against the 3.4.20 system headers on
2026-11-20):

- Released SDL3 has no `SDL_GamepadID`: gamepad instance ids are
  `SDL_JoystickID` (`SDL_GetGamepads(int *count)` returns
  `SDL_JoystickID *`). Enum-to-string converters follow
  `SDL_GetGamepadStringForType/Axis/Button` (there is no
  `SDL_GetGamepadTypeName`/`...TypeToString`). The `SDL_Event` union
  exposes gamepad events as `gdevice`, `gbutton`, `gaxis` (preview-era
  `ggamepad` does not exist).

- `SDL_RumbleJoystick(SDL_Joystick *, Uint16 low, Uint16 high, Uint32
  ms)` (and `SDL_StopRumble`) work on joystick handles; SDL3 has no
  separate haptic init flag. Queued effects are applied during device
  updates (`SDL_UpdateJoysticks()`). The Linux backend uploads
  `FF_RUMBLE` through evdev `EVIOCSFF`, so SDL rumble on a vpad goes
  through the daemon's FF bridge.

Status: implemented (`src/virtual/ff.c`, `src/virtual/sink_uinput.c`,
`src/physical/source_evdev.c`). The hazard of unanswered uploads blocking apps
for up to 30 s is closed: every slot's uinput fd is polled in the
daemon's epoll loop and each request is answered immediately. The
deterministic suite covers translation/bridge behavior with fake
sources; `tests/test_ff.c` adds a gated real-uinput upload/erase round
trip, and gated CLI/probe tests cover the full app → pad → daemon →
physical-source chain wherever `/dev/uinput` is usable.

Reference:

- <https://docs.kernel.org/input/uinput.html>
- `include/uapi/linux/uinput.h`, `drivers/input/misc/uinput.c`,
  `drivers/input/ff-core.c`
- <https://wiki.libsdl.org/SDL3/SDL_RumbleJoystick>

## 10. Permissions and packaging

`/dev/uinput` is powerful: it can create arbitrary keyboards and inject input.
Access must be restricted.

Recommended:

- a dedicated `vpad` group, or `TAG+="uaccess"` for the active user;
- udev rules for `/dev/uinput` and joystick-class input devices;
- a systemd user service with `Restart=always`;
- no world-writable `/dev/uinput`.

A system service can use `/etc/vpad/vpad.ini`; a user service should default to
`~/.config/vpad/vpad.ini`.

SteamOS/Steam Deck favors the user-service model because the root filesystem is
immutable/verified and out-of-tree kernel modules are fragile.

Platform facts confirmed on the development host (Fedora, systemd) and
in upstream bug reports:

- `/dev/uinput` is a `misc`-subsystem device
  (`/sys/devices/virtual/misc/uinput`). `udevadm control
  --reload-rules` only refreshes the loaded rule data; it never
  changes an existing device node. `udevadm trigger
  --subsystem-match=input` re-applies rules to gamepad nodes but not
  to the uinput node; `udevadm trigger --sysname-match=uinput` (or a
  full `udevadm trigger`) is required for the `vpad` group/`0660`
  rule to reach `/dev/uinput` without a reboot or module reload.
- New supplementary-group membership (`usermod -aG`) applies to new
  login sessions; within an existing session `sg <group> -c '...'` or
  `newgrp <group>` activates it without re-login. The systemd **user**
  manager keeps the group list captured at login and
  `systemctl --user daemon-reexec` does not refresh it (confirmed,
  systemd bug on Ubuntu Launchpad #1811295, reproduces on systemd
  249); only a fresh login or restarting `user@<uid>.service` updates
  it.

## 11. Key risks

1. Steam Input creates a second virtual pad for legacy games.
2. `EVIOCGRAB` does not block hidraw/hidapi access to physical controllers.
3. Physical controllers may lack a stable unique identity.
4. Identical virtual GUIDs make Cemu rely on enumeration order.
5. SDL may fail to map a virtual device if its identity is unusual.
6. Daemon restarts remove/recreate virtual pads.
7. `/dev/uinput` permissions and security.
8. SteamOS/Flatpak device access.
9. Force-feedback bridging complexity.
10. Motion/touchpad/DS4 features require uhid or DSU later.

Each risk and its mitigation is tracked in `ARCHITECTURE.md` and `PLAN.md`.

## 12. References

- Cemu input source:
  <https://github.com/cemu-project/Cemu/tree/main/src/input>
- Cemu controller guide:
  <https://cemu.cfw.guide/controller-configuration>
- PCSX2 input source:
  <https://github.com/PCSX2/pcsx2/blob/master/pcsx2/Input/SDLInputSource.cpp>
- PCSX2 controller docs:
  <https://pcsx2.net/docs/configuration/controllers>
- Steam Input:
  <https://wiki.archlinux.org/title/Steam#Steam_Input>
- Steam Input gamepad emulation:
  <https://partner.steamgames.com/doc/features/steam_controller/steam_input_gamepad_emulation_bestpractices>
- Linux uinput:
  <https://docs.kernel.org/input/uinput.html>
- Linux evdev interface (input.rst):
  <https://docs.kernel.org/input/input.html>
- Input event codes:
  <https://docs.kernel.org/input/event-codes.html>
- systemd udev input classification (`udev-builtin-input_id.c`):
  <https://github.com/systemd/systemd/blob/main/src/udev/udev-builtin-input_id.c>
- Linux uhid:
  <https://docs.kernel.org/hid/uhid.html>
- SDL Linux notes:
  <https://wiki.libsdl.org/SDL3/README-linux>
- SDL uinput detection discussion:
  <https://discourse.libsdl.org/t/uinput-controller/27972>
- SDL controller database:
  <https://github.com/mdqinc/SDL_GameControllerDB>
