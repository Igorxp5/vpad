# vpad User Guide

Everything needed to install vpad, get the permissions right, configure
it, and use the CLI. Design rationale lives in `docs/ARCHITECTURE.md`;
platform evidence in `docs/RESEARCH.md`; the README keeps only the quick
start.

## 1. What vpad does

vpad is a userspace daemon that keeps a fixed set of virtual Xbox 360
gamepads (`vpad Slot 1..N`) permanently present in the Linux input
system. Physical controllers are bound to those slots by policy, mapped
through profiles, and their force feedback is bridged in both directions.
Games and emulators (Cemu, PCSX2, Steam) always see the same controller
in the same slot, no matter which physical pad is connected.

## 2. Installation

### 2.1 From a release package

Prebuilt `.deb`, `.rpm` and Arch (`.pkg.tar.zst`) packages are published
on the GitHub Releases page:

```sh
sudo apt install ./vpad_<version>_amd64.deb     # Debian, Ubuntu, SteamOS
sudo dnf install ./vpad-<version>.x86_64.rpm    # Fedora
sudo pacman -U ./vpad-<version>-1-x86_64.pkg.tar.zst   # Arch Linux
```

The package scripts create the `vpad` system group (sysusers), add you
to it (the `sudo` invoker, or — when that is unknown, e.g. in RPM and
pacman scriptlets — every human user), and
install and reload the udev rules (on Arch the systemd/udev package
hooks apply them and the shipped `vpad.install` hook adds the users).
Group membership activates at the next login; after logging back in,
enable the service once per user:

```sh
systemctl --user enable --now vpad.service
```

### 2.2 From source

```sh
make                 # builds build/bin/vpad (GNU make, GCC 12+)
sudo make install    # full system setup, vpad-group membership included
```

`make install` stages:

- `/usr/bin/vpad` (override the prefix with `PREFIX=`),
- `/etc/vpad/vpad.ini.example` (a fully commented configuration),
- `/usr/lib/udev/rules.d/99-vpad.rules` — `vpad`-group access to
  `/dev/uinput` plus the pad classification fallback,
- `/usr/lib/udev/rules.d/99-vpad-ctl.rules` — `vpad`-group access to
  `/dev/vpad-ctl` (only used by the optional kernel sink, §9),
- `~`-independent systemd **user** unit `vpad.service` with
  `Restart=always`,
- the sysusers file that defines the `vpad` group,
- `/usr/local/lib/vpad/vpad-group-setup.sh` — the group-membership
  helper described below.

It then runs `systemd-sysusers`, runs the group-setup helper (which
adds the `sudo` invoker, or every human user, to the `vpad` group) and
reloads the udev rules, re-applying
them to existing devices (including the `/dev/uinput` node itself).
`sudo make uninstall` removes exactly those files. Staged installs
(`DESTDIR=...`, used by the packaging scripts) skip the sysusers/udev
and group steps.

### 2.3 Permissions

The daemon **never runs as root**. Access works through group
membership:

- `vpad` — read/write `/dev/uinput` (and `/dev/vpad-ctl` when the
  kernel sink is used),
- `input` — read the physical controller event nodes.

The `vpad` membership is automatic: packages and `sudo make install`
add you through the group-setup helper (§2.2). The `input` group is
**optional** — a daemon running inside your login session reads the
physical pads through the seat's device ACLs; add `input` only if you
run vpad outside a login session (`sudo usermod -aG input $USER`).

Membership (automatic or manual) only becomes effective at a fresh
login: the systemd user manager keeps the group list from login time,
so re-login before starting `vpad.service`. To use the groups
in one command without logging out: `sg vpad -c '...'`.

If `/dev/uinput` still shows `crw------- root root` after an upgrade,
the rule was reloaded but not re-applied:

```sh
sudo udevadm control --reload-rules && sudo udevadm trigger --sysname-match=uinput
```

`vpad doctor` (§7) reports exactly which permission is missing.

### 2.4 Running the daemon

```sh
systemctl --user enable --now vpad.service   # normal operation
journalctl --user -u vpad -f                 # follow its log
```

For a foreground run (development): `./build/bin/vpad`. SIGINT/SIGTERM
shut it down cleanly; with the default backend the virtual pads
disappear with the daemon (see §9 for persistence).

## 3. Configuration

### 3.1 Which file is used

First match wins:

1. `--config <path>` (must exist; a missing explicit file is an error),
2. `$VPAD_CONFIG` (also explicit),
3. `$XDG_CONFIG_HOME/vpad/vpad.ini`,
4. `~/.config/vpad/vpad.ini`,
5. `/etc/vpad/vpad.ini`.

With no file at all, built-in defaults apply (`slots = 1`). Copy the
example to the user location and edit:

```sh
mkdir -p ~/.config/vpad
cp /etc/vpad/vpad.ini.example ~/.config/vpad/vpad.ini
$EDITOR ~/.config/vpad/vpad.ini
vpad --check-config        # validate + print the effective config
```

`--check-config` prints the resolved path, every effective `[general]`
key, the slots, profiles and device sections, and the warning count.
Invalid values are fatal and report file and line; unknown keys only
warn.

### 3.2 `[general]` keys

| Key | Values | Meaning |
| --- | --- | --- |
| `slots` | 1..16 (default 1) | number of virtual pads, always present |
| `log_level` | `error\|warn\|info\|debug\|trace` | daemon verbosity |
| `auto_bind` | `first-free` (default), `sticky`, `fixed` | how a physical controller chooses its slot (§4) |
| `grab_failed` | `skip` (default), `continue` | what to do when another process holds a controller (`EVIOCGRAB` failed): ignore it, or read it without exclusive access |
| `socket` | absolute path (default `/run/user/<uid>/vpad/daemon.sock`) or `none` | query socket used by `vpad list` for live bindings |
| `sink` | `uinput` (default), `kernel` | which backend owns the virtual pads (§9) |
| `sink_path` | absolute path | control-node override (`/dev/uinput` or `/dev/vpad-ctl`) |

### 3.3 Slots, profiles and device sections

```ini
[slot1]
profile = auto        # auto | a declared profile | default | generic

[profile:dualshock4]
match = vidpid:054c:09cc   # identity tokens (OR); optional
a = BTN_SOUTH              # virtual control = physical evdev code(s)
left_x = ABS_X
left_x_invert = true       # per-axis options, see the example config

[device "vidpid:054c:09cc"]
profile = dualshock4    # wins over the slot profile for this unit
slot = 2                # optional pin: forces this unit to slot 2
```

- `default` and `generic` are built-in profiles that always resolve;
  a declared section with those names shadows the built-in (with a
  warning).
- `auto` selects the first declared profile whose `match` tokens hit the
  controller, falling back to `generic`.
- Identity keys (`[device "..."]`, `discover` output) are
  `vidpid:<vendor>:<product>`, `name:<glob>` or `serial:<serial>`; see
  `docs/ARCHITECTURE.md` §4.4.

## 4. Binding policies (`auto_bind`)

All policies honor an explicit `slot =` pin in a `[device "..."]`
section — a pinned unit always lands on (or is refused by, when
occupied) that slot.

- `first-free` (default): the lowest slot with no bound controller.
- `sticky`: a controller reclaims the slot it last had during this
  daemon run; useful when a game's controller index matters. The memory
  is runtime-only (lost on daemon restart).
- `fixed`: intended for fully pinned setups; units **without** a pin
  fall back to first-free so a partially pinned config still works.

When a slot conflict happens (a pinned or sticky unit wants an occupied
slot), the late arrival is warned about and ignored — the incumbent
keeps the slot. When all slots are full, extra controllers are warned
about and ignored.

## 5. Working with controllers: `discover`, `attach`, `map`

A typical bring-up of a new controller, from plug-in to playing:

```sh
vpad discover
```

lists every candidate device with its identity key and the profile that
would be chosen. Suppose it shows:

```text
/dev/input/event7  vidpid:054c:09cc  name="DUALSHOCK4 Wireless"
  candidate: yes   profile: generic (no match)
```

If a matching `[profile:...]` section already exists, attach the device
to it:

```sh
vpad attach vidpid:054c:09cc --profile dualshock4
```

`attach` merges a `[device "vidpid:054c:09cc"] profile = dualshock4`
section into the **user** config (it never writes `/etc`), refuses to
overwrite an existing section without `--yes`, and fails with a clear
message when the profile is not declared or no connected device matches
the key.

If no profile fits the controller yet, create one interactively:

```sh
vpad map vidpid:054c:09cc --profile myds4
```

The wizard walks the virtual controls one by one — it shows which
control to map (A, B, left stick X, ...) and waits (10 s per control,
`--timeout` to change) for you to press the corresponding button on the
physical controller. It records the pressed evdev code, rejects
duplicate codes, lets you skip a control, and lets you roll back. In a
terminal these are single keypresses — no Enter, and the key is not
echoed: `n` skips the control, `b` returns to the previous control and
re-prompts it (for when you pressed the wrong button), `q` cancels
without writing anything; any other key is ignored. (When stdin is a
pipe, for example in scripts, send one word per line instead: `n`, `q`,
`back`.) Many controllers report the D-pad as
a *hat*: D-pad up and down then share one evdev axis code
(`ABS_HAT0Y`) and left and right share another (`ABS_HAT0X`), with the
direction carried in the value sign. The wizard records that sign too,
so all four D-pad directions map correctly instead of colliding. It then
writes the
`[profile:myds4]` section and the `[device ...]` attach, and tells you
to restart the daemon (or reload the config by restarting the service):

```sh
systemctl --user restart vpad
vpad list
```

`vpad map` without a device key maps the single connected candidate.

The daemon may stay running while you map. `vpad map` takes exclusive
access of the controller, which needs the daemon to let go of the grab
it holds on a bound pad: when the query socket is reachable (§8) the
wizard asks the daemon to release the controller for the session and the
daemon re-grabs it as soon as mapping ends. If a *different* program
holds the controller exclusively — most often **Steam Input** — the
wizard cannot read any press and stops with a clear error naming the
holder's device path. Disable Steam Input for that controller (or close
the program) and run `vpad map` again; `vpad doctor` reports Steam Input
pads. The same error appears when the socket is disabled
(`socket = none`) and the daemon itself still holds the grab.

## 6. Status: `list`

```sh
vpad list
```

prints the configured slots, the virtual pads currently present in the
input system (name, identity, version), and — when the daemon's query
socket is reachable (`[general] socket`, `--socket`) — the live
source-to-slot bindings. Run `vpad list` while unplugging a controller:
the slot returns to the neutral state and stays empty.

## 7. Health check: `doctor`

```sh
vpad doctor            # exit 0 = no problems, exit 1 = problems found
```

Checks:

- the uinput node exists and is readable+writable by your user (the
  `vpad` group);
- with `sink = kernel`, the control node `/dev/vpad-ctl` exists and is
  accessible; otherwise it reports the daemon would fall back to uinput;
- physical event nodes are readable (the `input` group) and grabbable;
- Steam Input virtual pads (`28de:11ff`) that would duplicate events —
  with the recommended Steam settings to turn them off;
- config sanity.

Each problem is printed as an actionable line naming the file, device
and the fix.

## 8. Force feedback

Rumble and other effects uploaded by a game on `vpad Slot N` are
answered immediately on the pad (applications never block), translated
to the bound physical controller, and degraded safely when the
controller cannot represent the effect (e.g. constant → rumble). With no
controller bound, effects are accepted and discarded. Condition effects
are not advertised by the pads and rejected by the kernel — documented
behavior.

## 9. Persistent pads: the optional kernel sink

With the default `sink = uinput`, the virtual pads are owned by the
daemon and disappear while it restarts. The optional **kernel sink**
(`src/kernel/vpad_ctl.c`) keeps them alive across daemon restarts: a small
kernel module owns the pad devices, the daemon attaches to it through
`/dev/vpad-ctl`, and policy, mapping and force feedback stay entirely
in userspace.

Enabling it:

```sh
# From a distro package: installs DKMS sources and builds the module for
# the running kernel (Debian/Ubuntu/Arch) or installs the akmods package
# that rebuilds for every kernel (Fedora/RHEL).
sudo apt install ./vpad-dkms_<version>_all.deb     # or: dnf install ./akmod-vpad-*.rpm
sudo pacman -U ./vpad-dkms-<version>-1-any.pkg.tar.zst   # Arch Linux
sudo modprobe vpad_ctl
# with any install the udev rule 99-vpad-ctl.rules already grants the
# vpad group access to /dev/vpad-ctl
```

```ini
[general]
sink = kernel
# sink_path = /dev/vpad-ctl   # only needed for a non-default node
```

Building the module by hand instead (from a source checkout) is also
supported: `make kernel` builds `build/kernel/vpad_ctl.ko`, which you load
with `sudo insmod build/kernel/vpad_ctl.ko`.

Behavior:

- The daemon **re-adopts** the pads of a previous run instead of
  recreating them (`re-adopted persistent virtual pad ...` in the log);
  recreation is refused (`-EEXIST`) when the module holds a pad with a
  different identity or capabilities.
- Stopping or killing the daemon never removes the pads; they stay
  present until an explicit destroy or the module is unloaded. To
  remove one pad without unloading the module, use the development
  tool built by `make test`: `build/bin/vpad-sink-ctl destroy N`
  (`vpad-sink-ctl query N` shows what a slot currently holds).
- Force feedback on the pads is routed through the daemon to the bound
  controller exactly as with uinput.
- **The module is never required.** With `sink = kernel` but no loaded
  module (or an inaccessible node), the daemon logs an error and falls
  back to uinput; `vpad doctor` reports the situation. `vpad` remains
  rootless: loading the module is a one-time, explicit admin action.

## 10. Steam, Cemu and PCSX2 notes

- Keep **Steam Input off** for games where vpad's pad should be the only
  controller (Steam otherwise adds a second virtual pad, which
  `vpad doctor` detects). Recommendations: disable Steam Input globally
  or per-game; use desktop configuration only when needed.
- Cemu and PCSX2 see the pads as ordinary Xbox 360 pads (XInput-style
  `045e:028e`, version `0x0114 + slot`); point them at the
  `/dev/input/event*` node of the desired slot, or let SDL enumerate the
  stable name `vpad Slot N`.
- Because slot identity is stable, per-game controller settings survive
  physical controller changes.

## 11. Testing a setup

```sh
make test WERROR=1                          # full deterministic suite
make probe-tests                            # SDL3 probe suite only (stop the
                                            # vpad user service first)
./build/bin/vpad doctor                     # what is wrong on this machine
./build/bin/vpad --once                     # create pads, neutral, exit
```

Hardware-dependent tests (uinput, SDL3, the kernel sink, packaging
tools) skip with a reason when the dependency is missing; the summary
counts skips. See README.md for the optional dependencies that unlock
them.
