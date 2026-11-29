#!/bin/sh
# run_cli_tests.sh - black-box tests for the `vpad` CLI.
# Usage: sh run_cli_tests.sh <vpad-binary> <example-ini-path> [repo-dir]
#
# Deterministic: HOME/XDG_CONFIG_HOME/VPAD_CONFIG are pointed into a
# throwaway temp dir. uinput-dependent success tests skip when the host
# does not allow creating devices through /dev/uinput. Prints one
# SUMMARY line.

set -u

VPAD=${1:?usage: run_cli_tests.sh <vpad-binary> <example-ini> [repo-dir]}
EXAMPLE_INI=${2:-}
REPO_DIR=${3:-}

ran=0
passed=0
skipped=0
failed=0

ok() { ran=$((ran + 1)); passed=$((passed + 1)); echo "ok   $1"; }
bad() { ran=$((ran + 1)); failed=$((failed + 1)); echo "FAIL $1"; }
skip() { ran=$((ran + 1)); skipped=$((skipped + 1)); echo "SKIP $1: $2"; }

# Check exit code and optionally that stdout/stderr contain a substring.
# check <desc> <expected-rc> <needle-or--> <command...>
check() {
    desc=$1
    want=$2
    needle=$3
    shift 3
    out=$("$@" 2>&1)
    rc=$?
    if [ "$rc" -ne "$want" ]; then
        bad "$desc (exit $rc, expected $want); output: $out"
        return
    fi
    if [ "$needle" != "-" ] && ! printf '%s' "$out" | grep -qF -- "$needle"; then
        bad "$desc (output missing '$needle'); output: $out"
        return
    fi
    ok "$desc"
}

tmp=$(mktemp -d /tmp/opencode/vpad-cli.XXXXXX 2>/dev/null || \
      mktemp -d /tmp/vpad-cli.XXXXXX)
trap 'rm -rf "$tmp"' EXIT

export HOME="$tmp/home"
export XDG_CONFIG_HOME="$tmp/xdg"
unset VPAD_CONFIG
mkdir -p "$HOME" "$XDG_CONFIG_HOME"

# --- usage errors ------------------------------------------------------------
check "unknown option exits 2" 2 "unknown option" "$VPAD" --bogus
check "missing --config value exits 2" 2 "requires an argument" \
    "$VPAD" --config
check "missing --uinput-path value exits 2" 2 "requires an argument" \
    "$VPAD" --uinput-path
check "--help exits 0" 0 "usage:" "$VPAD" --help
check "--version exits 0" 0 "vpad" "$VPAD" --version

# --- defaults when no config exists ------------------------------------------
# Guard: if the host has a system config, the documented last candidate wins
# and the "defaults" assertions below would not apply.
if [ -r /etc/vpad/vpad.ini ]; then
    skip "defaults without any config" "/etc/vpad/vpad.ini exists on host"
else
    check "--check-config uses built-in defaults" 0 \
        "config file: none (built-in defaults)" "$VPAD" --check-config
    check "default slots = 1" 0 "slots = 1" "$VPAD" --check-config
    check "default log_level = info" 0 "log_level = info" "$VPAD" --check-config
fi

# --- valid explicit config ----------------------------------------------------
cat > "$tmp/good.ini" <<'EOF'
[general]
slots = 2
log_level = debug

[slot1]
bind = first-free
profile = auto

[slot2]
profile = xbox360

[profile:xbox360]
match = vidpid:045e:028e
a = BTN_SOUTH
EOF
check "valid config accepted" 0 "config file: $tmp/good.ini (explicit)" \
    "$VPAD" --check-config --config "$tmp/good.ini"
check "slots from file" 0 "slots = 2" \
    "$VPAD" --check-config --config "$tmp/good.ini"
check "slot2 profile resolved" 0 "slot 2: bind = first-free, profile = xbox360" \
    "$VPAD" --check-config --config "$tmp/good.ini"

# --- error paths ---------------------------------------------------------------
cat > "$tmp/malformed.ini" <<'EOF'
[general]
slots = 1
this is not a valid line
EOF
check "malformed INI fails" 1 "expected 'key = value'" \
    "$VPAD" --check-config --config "$tmp/malformed.ini"
out=$("$VPAD" --check-config --config "$tmp/malformed.ini" 2>&1)
if printf '%s' "$out" | grep -qF "$tmp/malformed.ini" && \
   printf '%s' "$out" | grep -qF "line 3"; then
    ok "malformed INI reports file and line"
else
    bad "malformed INI reports file and line; output: $out"
fi

check "missing explicit config fails clearly" 1 "cannot open config file" \
    "$VPAD" --check-config --config "$tmp/does-not-exist.ini"

printf '[general]\nslots = 0\n' > "$tmp/slots0.ini"
check "invalid slots value fails" 1 "invalid value for 'slots'" \
    "$VPAD" --check-config --config "$tmp/slots0.ini"

printf '[general]\nlog_level = loud\n' > "$tmp/level.ini"
check "invalid log_level fails" 1 "invalid value for 'log_level'" \
    "$VPAD" --check-config --config "$tmp/level.ini"

printf '[general]\nsink = uhid\n' > "$tmp/sinkbad.ini"
check "invalid sink backend fails" 1 "invalid value for 'sink'" \
    "$VPAD" --check-config --config "$tmp/sinkbad.ini"

printf '[general]\nsink_path = relative/node\n' > "$tmp/sinkpath.ini"
check "relative sink_path fails" 1 "invalid value for 'sink_path'" \
    "$VPAD" --check-config --config "$tmp/sinkpath.ini"

printf '[general]\nslots = 1\nsink = kernel\nsink_path = /tmp/vpad-ctl-test\n' \
    > "$tmp/sinkok.ini"
check "sink and sink_path parse and are reported" 0 "sink = kernel" \
    "$VPAD" --check-config --config "$tmp/sinkok.ini"

printf '[general]\nslots = 1\n' > "$tmp/sinkdef.ini"
check "sink defaults to uinput" 0 "sink = uinput" \
    "$VPAD" --check-config --config "$tmp/sinkdef.ini"

printf '[general]\nslots = 1\n[slot1]\nprofile = missing\n' > "$tmp/prof.ini"
check "undefined profile reference fails" 1 "no matching [profile:missing]" \
    "$VPAD" --check-config --config "$tmp/prof.ini"

printf '[general]\nslots = 1\nbogus_key = 7\n' > "$tmp/unknown.ini"
check "unknown key warns without failing" 0 "unknown key 'bogus_key'" \
    "$VPAD" --check-config --config "$tmp/unknown.ini"

# --- profile bodies, device sections and subcommands --------------------------
printf '[profile:p]\na = NOT_A_CODE\n' > "$tmp/badcode.ini"
check "unknown evdev code in profile fails" 1 "unknown evdev code" \
    "$VPAD" --check-config --config "$tmp/badcode.ini"

printf '[profile:p]\nmatch = magic:foo\n' > "$tmp/badmatch.ini"
check "unknown match scheme fails" 1 "invalid match 'magic:foo'" \
    "$VPAD" --check-config --config "$tmp/badmatch.ini"

printf '[device "not-a-key"]\nprofile = auto\n' > "$tmp/baddev.ini"
check "invalid device key fails" 1 "invalid device key 'not-a-key'" \
    "$VPAD" --check-config --config "$tmp/baddev.ini"

printf '[profile:p]\ndpad_up = ABS_HAT0Y\n' > "$tmp/badhat.ini"
check "hat axis without polarity fails" 1 "explicit polarity" \
    "$VPAD" --check-config --config "$tmp/badhat.ini"

printf '[profile:p]\na = BTN_A\nb = BTN_SOUTH\n' > "$tmp/dupsrc.ini"
check "duplicate physical code across controls fails" 1 "mapped twice" \
    "$VPAD" --check-config --config "$tmp/dupsrc.ini"

printf '[profile:p]\nleft_x_min = 5\nleft_x_max = 4\n' > "$tmp/badrange.ini"
check "inverted axis range fails" 1 "must be less than max" \
    "$VPAD" --check-config --config "$tmp/badrange.ini"

cat > "$tmp/m3.ini" <<'EOF'
[general]
slots = 4

[profile:fakes]
match = vidpid:1234:5678, name:vpad FakeSource *
a = BTN_A
dpad_up = BTN_DPAD_UP
left_x = ABS_X
left_x_deadzone = 500
lt_button = BTN_TL2

[device "name:vpad FakeSource *"]
profile = fakes
EOF
check "full profile config validates" 0 "profile 'fakes': match =" \
    "$VPAD" --check-config --config "$tmp/m3.ini"
check "profile config prints device sections" 0 \
    "device \"name:vpad FakeSource *\": slot = 0, profile = fakes" \
    "$VPAD" --check-config --config "$tmp/m3.ini"

# Subcommand usage errors (no devices needed).
check "unknown subcommand exits 2" 2 "unknown subcommand" "$VPAD" bogus
check "two subcommands exit 2" 2 "more than one subcommand" \
    "$VPAD" discover list
check "missing --input-dir value exits 2" 2 "requires an argument" \
    "$VPAD" discover --input-dir
check "--help mentions discover and list" 0 "discover" "$VPAD" --help
out=$("$VPAD" --help 2>&1)
if printf '%s' "$out" | grep -qF "list "; then
    ok "--help documents the list subcommand"
else
    bad "--help documents the list subcommand; output: $out"
fi

# discover/list over a junk input dir (non-evdev files) and a missing dir.
mkdir -p "$tmp/junkinput"
printf 'junk' > "$tmp/junkinput/event0"
printf 'junk' > "$tmp/junkinput/event1"
check "discover on non-evdev files exits 0 with notes" 0 \
    "not an evdev device" "$VPAD" discover --input-dir "$tmp/junkinput"
check "discover on missing dir exits 1" 1 "cannot open input directory" \
    "$VPAD" discover --input-dir "$tmp/no-such-input-dir"
check "list with no live pads exits 0" 0 "live pads: none" \
    "$VPAD" list --input-dir "$tmp/junkinput"
check "list prints configured slots" 0 "slot 1: bind = first-free" \
    "$VPAD" list --config "$tmp/good.ini" --input-dir "$tmp/junkinput"

# --- `vpad doctor` (deterministic paths, pinned exit codes) -------------------
# /dev/null stands in for a readable+writable uinput node; an empty dir
# for an input directory with no devices. Exit contract: 0 = no
# problems, 1 = problems found, 2 = usage.
mkdir -p "$tmp/emptyinput"
check "doctor reports no problems on a usable environment" 0 "0 problem(s)" \
    "$VPAD" doctor --uinput-path /dev/null --input-dir "$tmp/emptyinput"
check "doctor flags a missing uinput node" 1 "is missing" \
    "$VPAD" doctor --uinput-path "$tmp/no-such-uinput-node" \
    --input-dir "$tmp/emptyinput"
check "doctor flags an unopenable input directory" 1 \
    "cannot open input directory" \
    "$VPAD" doctor --uinput-path /dev/null --input-dir "$tmp/no-such-input-dir"
out=$("$VPAD" doctor --uinput-path /dev/null --input-dir "$tmp/junkinput" 2>&1)
if printf '%s' "$out" | grep -qF "0 problem(s)"; then
    ok "doctor ignores non-evdev nodes in the input dir"
else
    bad "doctor ignores non-evdev nodes in the input dir; output: $out"
fi
out=$("$VPAD" --help 2>&1)
if printf '%s' "$out" | grep -qF "doctor"; then
    ok "--help documents the doctor subcommand"
else
    bad "--help documents the doctor subcommand; output: $out"
fi

# --- query socket config keys and the offline/daemon views --------------------
printf '[general]\nslots = 1\nsocket = none\n' > "$tmp/nosock.ini"
check "list honors socket = none" 0 "query socket disabled" \
    "$VPAD" list --config "$tmp/nosock.ini" --input-dir "$tmp/junkinput"
check "check-config shows socket = none" 0 "query socket = (disabled)" \
    "$VPAD" --check-config --config "$tmp/nosock.ini"
check "list reports an unreachable daemon clearly" 0 \
    "not reachable at '$tmp/no-daemon.sock'" \
    "$VPAD" list --socket "$tmp/no-daemon.sock" --input-dir "$tmp/junkinput"
out=$(XDG_RUNTIME_DIR="$tmp/runtimedir" "$VPAD" list --input-dir "$tmp/junkinput" 2>&1)
if printf '%s' "$out" | grep -qF \
    "not reachable at '$tmp/runtimedir/vpad/daemon.sock'"; then
    ok "default socket path derives from XDG_RUNTIME_DIR"
else
    bad "default socket path derives from XDG_RUNTIME_DIR; output: $out"
fi
printf '[general]\nslots = 1\nsocket = relative/sock\n' > "$tmp/badsock.ini"
check "relative socket path fails" 1 "absolute path" \
    "$VPAD" --check-config --config "$tmp/badsock.ini"
check "--socket requires an argument" 2 "requires an argument" \
    "$VPAD" list --socket
out=$("$VPAD" --help 2>&1)
if printf '%s' "$out" | grep -qF -- "--socket"; then
    ok "--help documents --socket"
else
    bad "--help documents --socket; output: $out"
fi

# --- attach/map CLI error paths (no hardware needed) ---------------------------
mkdir -p "$tmp/attachempty"
printf '[general]\nslots = 1\n\n[profile:known]\na = BTN_SOUTH\n' \
    > "$tmp/attach.ini"
check "attach without a device key exits 2" 2 "expects a device key" \
    "$VPAD" attach --profile known --config "$tmp/attach.ini"
check "attach without --profile exits 2" 2 "expects --profile" \
    "$VPAD" attach "vidpid:045e:028e" --config "$tmp/attach.ini"
check "attach with an invalid device key exits 2" 2 "invalid device key" \
    "$VPAD" attach "nosuchscheme:x" --profile known \
    --config "$tmp/attach.ini"
check "attach with an unknown profile fails clearly" 1 "unknown profile" \
    "$VPAD" attach "vidpid:045e:028e" --profile nosuch \
    --config "$tmp/attach.ini" --input-dir "$tmp/attachempty"
check "attach rejects the 'auto' pseudo profile" 1 "unknown profile" \
    "$VPAD" attach "vidpid:045e:028e" --profile auto \
    --config "$tmp/attach.ini" --input-dir "$tmp/attachempty"
check "attach with no matching controller fails clearly" 1 \
    "no connected controller matches" \
    "$VPAD" attach "vidpid:9999:9999" --profile known \
    --config "$tmp/attach.ini" --input-dir "$tmp/attachempty"
check "map with an invalid profile name exits 2" 2 "invalid profile name" \
    "$VPAD" map --profile "bad name" --config "$tmp/attach.ini" \
    --input-dir "$tmp/attachempty"
check "map with a bad --timeout exits 2" 2 "--timeout expects" \
    "$VPAD" map --timeout 0 --config "$tmp/attach.ini" \
    --input-dir "$tmp/attachempty"
check "map with a missing --timeout value exits 2" 2 "requires an argument" \
    "$VPAD" map --timeout
check "map with no controller connected fails clearly" 1 \
    "no controller is connected" \
    "$VPAD" map --config "$tmp/attach.ini" --input-dir "$tmp/attachempty"
check "attach and map are documented in --help" 0 "attach" "$VPAD" --help
out=$("$VPAD" --help 2>&1)
if printf '%s' "$out" | grep -qF "map"; then
    ok "map is documented in --help"
else
    bad "map is documented in --help; output: $out"
fi

# --- runtime: virtual pad lifecycle --------------------------------------------
printf '[general]\nslots = 2\n' > "$tmp/two.ini"

if [ -w /dev/uinput ] && [ -r /dev/uinput ]; then have_uinput=1; else have_uinput=0; fi

# Error paths that work without uinput access.
check "missing uinput node fails clearly" 1 "cannot open uinput device node" \
    "$VPAD" --once --config "$tmp/two.ini" \
    --uinput-path "$tmp/no-such-uinput-node"
out=$("$VPAD" --once --config "$tmp/two.ini" --uinput-path \
      "$tmp/no-such-uinput-node" 2>&1)
if printf '%s' "$out" | grep -qF "$tmp/no-such-uinput-node"; then
    ok "uinput error message names the failing node"
else
    bad "uinput error message names the failing node; output: $out"
fi

check "non-uinput node fails with ioctl context" 1 "UI_SET_EVBIT" \
    "$VPAD" --once --config "$tmp/two.ini" --uinput-path /dev/null

if [ "$have_uinput" -eq 0 ]; then
    check "daemon without uinput access exits 1" 1 \
        "cannot open uinput device node" "$VPAD" --config "$tmp/two.ini"
else
    skip "daemon without uinput access exits 1" "/dev/uinput is writable here"

    check "--once creates and destroys both pads" 0 \
        "destroyed virtual pad 'vpad Slot 2'" \
        "$VPAD" --once --config "$tmp/two.ini"
    out=$("$VPAD" --once --config "$tmp/two.ini" 2>&1)
    if printf '%s' "$out" | grep -qF "created virtual pad 'vpad Slot 1'" && \
       printf '%s' "$out" | grep -qF "created virtual pad 'vpad Slot 2'" && \
       printf '%s' "$out" | grep -qF "emitted neutral state reports on 2"; then
        ok "--once reports creation, slot order and neutral baseline"
    else
        bad "--once reports creation, slot order and neutral baseline; output: $out"
    fi

    # Graceful shutdown: SIGTERM must exit 0 after destroying the pads.
    "$VPAD" --config "$tmp/two.ini" >"$tmp/daemon.log" 2>&1 &
    daemon_pid=$!
    sleep 0.5
    kill -TERM "$daemon_pid" 2>/dev/null
    rc=0
    wait "$daemon_pid" || rc=$?
    if [ "$rc" -eq 0 ] && \
       grep -qF "shutting down" "$tmp/daemon.log" && \
       grep -qF "destroyed virtual pad 'vpad Slot 2'" "$tmp/daemon.log"; then
        ok "SIGTERM shuts the daemon down cleanly (exit 0)"
    else
        bad "SIGTERM shuts the daemon down cleanly (exit 0); rc=$rc log: $(cat "$tmp/daemon.log")"
    fi
fi

# --- runtime: physical source binding, disconnect and grab policy -------------
# These integration tests need a writable /dev/uinput (both the daemon pads
# and the fake physical source are uinput devices) plus the
# vpad-fake-source test tool (VPAD_FAKE_SOURCE_BIN). Otherwise they skip.

FAKE_SRC=${VPAD_FAKE_SOURCE_BIN:-}

wait_log() {
    # wait_log <file> <fixed-string needle> <max iterations of 0.5 s>
    wl_i=0
    while [ "$wl_i" -lt "$3" ]; do
        if grep -qF -- "$2" "$1"; then
            return 0
        fi
        sleep 0.5
        wl_i=$((wl_i + 1))
    done
    return 1
}

wait_log_re() {
    # wait_log_re <file> <grep -E regex> <max iterations of 0.5 s>
    wlr_i=0
    while [ "$wlr_i" -lt "$3" ]; do
        if grep -qE -- "$2" "$1"; then
            return 0
        fi
        sleep 0.5
        wlr_i=$((wlr_i + 1))
    done
    return 1
}

term_pid() {
    # term_pid <pid>: SIGTERM, then SIGKILL, each bounded. A daemon
    # wedged in the kernel (D state) can never be reaped, so the suite
    # must not sit in a bare wait() on it: report failure and move on.
    tp_i=0
    kill -TERM "$1" 2>/dev/null
    while kill -0 "$1" 2>/dev/null && [ "$tp_i" -lt 40 ]; do
        sleep 0.5
        tp_i=$((tp_i + 1))
    done
    if kill -0 "$1" 2>/dev/null; then
        kill -KILL "$1" 2>/dev/null
        tp_i=0
        while kill -0 "$1" 2>/dev/null && [ "$tp_i" -lt 20 ]; do
            sleep 0.5
            tp_i=$((tp_i + 1))
        done
    fi
    ! kill -0 "$1" 2>/dev/null
}

if [ "$have_uinput" -eq 0 ] || [ -z "$FAKE_SRC" ] || [ ! -x "$FAKE_SRC" ]; then
    skip "daemon binds fake physical source" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "disconnect releases slot with neutral state" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "daemon never binds its own virtual pads" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "grab_failed=skip skips a contended device" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "grab_failed=continue reads a contended device" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "auto profile selection logs the chosen profile" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "discover reports identity and chosen profile" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "list finds the live virtual pad" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "list shows live bindings from the running daemon" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "stale query socket is reclaimed and replaced by the listener" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "query socket removed on daemon shutdown" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "FF uploads from an app are answered through the bridge" \
        "needs a readable+writable /dev/uinput and vpad-fake-source"
    skip "bridge maps uploads to the physical source and forwards plays" \
        "needs a readable+writable /dev/uinput and vpad-fake-source"
    skip "sticky reconnect reclaims the remembered slot" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "device slot = pin overrides first-free placement" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "pin conflict with an occupied slot ignores the late arrival" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "slot exhaustion warns and ignores the extra source" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "attach merges a device section the daemon loads" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "attach refuses to overwrite the existing section without --yes" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "map wizard writes a profile and attach from key presses" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "map wizard cancel writes nothing" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "map wizard times out without key presses" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "map wizard releases and re-grabs a daemon-held controller" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "map without the daemon socket reports the exclusive holder" \
        "needs a writable /dev/uinput and vpad-fake-source"
    skip "sink = kernel falls back to uinput when the node is missing" \
        "needs a writable /dev/uinput"
    skip "sink = kernel keeps pads alive across a daemon restart" \
        "needs the loaded vpad_ctl module and an accessible /dev/vpad-ctl"
    skip "sink = kernel forwards FF through the vpad_ctl module" \
        "needs the loaded vpad_ctl module and an accessible /dev/vpad-ctl"
else
    # slots = 4 and name-based needles: hosts with a real joystick present
    # bind it to the first free slot, so the fake source may land in a
    # later one. socket = none keeps test daemons off the shared default
    # query socket.
    printf '[general]\nslots = 4\nsocket = none\nlog_level = debug\n' > "$tmp/m2.ini"

    # Hotplug add -> classification -> first-free bind -> forwarding ->
    # device destroyed -> release + neutral emit.
    "$VPAD" --config "$tmp/m2.ini" >"$tmp/m2a.log" 2>&1 &
    m2a=$!
    sleep 0.5
    "$FAKE_SRC" --name "vpad FakeSource Test" --duration 4 --press-at 1 \
        >"$tmp/fake1.log" 2>&1 &
    fake1=$!
    if wait_log "$tmp/m2a.log" "bound to source 'vpad FakeSource Test'" 20; then
        ok "daemon binds fake physical source"
    else
        bad "daemon binds fake physical source; log: $(cat "$tmp/m2a.log")"
    fi
    wait "$fake1" 2>/dev/null
    if wait_log "$tmp/m2a.log" \
        "released source 'vpad FakeSource Test'; emitted neutral state" 16; then
        ok "disconnect releases slot with neutral state"
    else
        bad "disconnect releases slot with neutral state; log: $(cat "$tmp/m2a.log")"
    fi
    if grep -qE "'vpad Slot [0-9]+' bound" "$tmp/m2a.log"; then
        bad "daemon must never bind its own virtual pad"
    else
        ok "daemon never binds its own virtual pads"
    fi
    kill -TERM "$m2a" 2>/dev/null
    wait "$m2a" 2>/dev/null

    # Grab conflict: daemon A holds the exclusive grab on the fake source;
    # daemon B must skip (default) or read anyway (continue) per config.
    "$VPAD" --config "$tmp/m2.ini" >"$tmp/m2b.log" 2>&1 &
    m2b=$!
    sleep 0.5
    "$FAKE_SRC" --name "vpad GrabTarget" --duration 8 --press-at 1 \
        >"$tmp/fake2.log" 2>&1 &
    fake2=$!
    if ! wait_log "$tmp/m2b.log" "bound to source 'vpad GrabTarget'" 20; then
        bad "daemon A must grab the fake source; log: $(cat "$tmp/m2b.log")"
    fi
    sleep 1

    "$VPAD" --config "$tmp/m2.ini" >"$tmp/m2c.log" 2>&1 &   # default skip
    m2c=$!
    if wait_log "$tmp/m2c.log" "grabbing source" 24 && \
       grep -qF "skipping the device" "$tmp/m2c.log"; then
        ok "grab_failed=skip skips a contended device"
    else
        bad "grab_failed=skip skips a contended device; log: $(cat "$tmp/m2c.log")"
    fi
    kill -TERM "$m2c" 2>/dev/null
    wait "$m2c" 2>/dev/null

    printf '[general]\nslots = 4\nsocket = none\ngrab_failed = continue\n' > "$tmp/m2cont.ini"
    "$VPAD" --config "$tmp/m2cont.ini" >"$tmp/m2d.log" 2>&1 &
    m2d=$!
    if wait_log "$tmp/m2d.log" "continuing without exclusive access" 24 && \
       grep -qF "bound to source 'vpad GrabTarget'" "$tmp/m2d.log"; then
        ok "grab_failed=continue reads a contended device"
    else
        bad "grab_failed=continue reads a contended device; log: $(cat "$tmp/m2d.log")"
    fi
    kill -TERM "$m2d" 2>/dev/null
    wait "$m2d" 2>/dev/null
    wait "$fake2" 2>/dev/null
    kill -TERM "$m2b" 2>/dev/null
    wait "$m2b" 2>/dev/null

    # Error path: a candidate node that stays inaccessible (a foreign
    # root-only node; udev never applies permissions) must be retried
    # briefly, then given up without taking the daemon down.
    mkdir -p "$tmp/badnode"
    : > "$tmp/badnode/event77"
    chmod 000 "$tmp/badnode/event77"
    printf '[general]\nslots = 1\nsocket = none\nlog_level = debug\n' > "$tmp/m2e.ini"
    "$VPAD" --config "$tmp/m2e.ini" --input-dir "$tmp/badnode" >"$tmp/m2e.log" 2>&1 &
    m2e=$!
    if wait_log "$tmp/m2e.log" "giving up after 4 retries" 20 && \
       grep -qF "retry 4/4" "$tmp/m2e.log"; then
        ok "an inaccessible candidate node is retried and given up cleanly"
    else
        bad "an inaccessible candidate node is retried and given up cleanly; log: $(cat "$tmp/m2e.log")"
    fi
    kill -TERM "$m2e" 2>/dev/null
    if wait "$m2e" 2>/dev/null && grep -qF "exiting with 0" "$tmp/m2e.log"; then
        ok "the daemon survives an inaccessible candidate node"
    else
        bad "the daemon survives an inaccessible candidate node; log: $(cat "$tmp/m2e.log")"
    fi
    chmod 600 "$tmp/badnode/event77"

    # --- profile selection, discover and list ----------------------------------
    # A stale socket file at the requested path must be reclaimed.
    touch "$tmp/m3d.sock"
    # Device-section `profile =` override wins over the slot's auto.
    "$VPAD" --config "$tmp/m3.ini" --socket "$tmp/m3d.sock" \
        >"$tmp/m3a.log" 2>&1 &
    m3a=$!
    sleep 0.5
    "$FAKE_SRC" --name "vpad FakeSource Prof" --duration 10 --press-at 2 \
        >"$tmp/fake3.log" 2>&1 &
    fake3=$!
    if wait_log "$tmp/m3a.log" \
        "(profile 'fakes': device section override)" 20; then
        ok "device-section profile override is applied at bind time"
    else
        bad "device-section profile override is applied at bind time; log: $(cat "$tmp/m3a.log")"
    fi

    # discover (read-only) reports identity, candidate status and the
    # profile the daemon would choose for the live fake source.
    out=$("$VPAD" discover --config "$tmp/m3.ini" --input-dir /dev/input 2>&1)
    if printf '%s' "$out" | grep -qF "'vpad FakeSource Prof'" && \
       printf '%s' "$out" | grep -qF "candidate: yes" && \
       printf '%s' "$out" | grep -qF "identity key: vidpid:1234:5678" && \
       printf '%s' "$out" | grep -qF "profile: 'fakes'"; then
        ok "discover reports identity and the chosen profile"
    else
        bad "discover reports identity and the chosen profile; output: $out"
    fi

    # list finds the daemon's live virtual pads by name and version.
    out=$("$VPAD" list --config "$tmp/m3.ini" --socket "$tmp/m3d.sock" \
        --input-dir /dev/input 2>&1)
    if printf '%s' "$out" | grep -qF "live pad:" && \
       printf '%s' "$out" | grep -qF "'vpad Slot 1' id 045e:028e (slot 1)"; then
        ok "list finds the live virtual pad"
    else
        bad "list finds the live virtual pad; output: $out"
    fi

    # The daemon reclaimed the pre-created stale socket file and now
    # listens on it.
    if grep -qF "query socket: $tmp/m3d.sock" "$tmp/m3a.log" && \
       [ -S "$tmp/m3d.sock" ]; then
        ok "stale query socket is reclaimed and replaced by the listener"
    else
        bad "stale query socket is reclaimed and replaced by the listener; log: $(cat "$tmp/m3a.log")"
    fi

    # `vpad list` queries the live daemon over the socket and shows the
    # current source-to-slot binding.
    if printf '%s' "$out" | grep -qF \
        "daemon: reachable at '$tmp/m3d.sock'" && \
       printf '%s' "$out" | grep -qF "bound: 'vpad FakeSource Prof'" && \
       printf '%s' "$out" | grep -qF "key vidpid:1234:5678" && \
       printf '%s' "$out" | grep -qF "profile 'fakes'"; then
        ok "list shows live bindings from the running daemon"
    else
        bad "list shows live bindings from the running daemon; output: $out"
    fi

    wait "$fake3" 2>/dev/null
    kill -TERM "$m3a" 2>/dev/null
    wait "$m3a" 2>/dev/null

    # Clean shutdown: the socket file is gone (no stray sockets).
    if [ ! -e "$tmp/m3d.sock" ]; then
        ok "query socket removed on daemon shutdown"
    else
        bad "query socket removed on daemon shutdown; file still present"
    fi

    # auto without any configured profile falls back to built-in generic.
    if grep -qE "vpad FakeSource Test.*bound to slot [0-9]+ \(profile 'generic'" "$tmp/m2a.log"; then
        ok "auto with no matching profile falls back to built-in generic"
    else
        bad "auto with no matching profile falls back to built-in generic; log: $(cat "$tmp/m2a.log")"
    fi

    # --- force feedback bridge end to end --------------------------------------
    # Chain: client uploads on the daemon's pad -> the daemon answers the
    # kernel request (the hazard: an unanswered upload blocks the app
    # for 30 s) -> translates it -> EVIOCSFF on the fake source, which
    # services it and logs it. Plays are forwarded as EV_FF events.
    printf '[general]\nslots = 4\nsocket = none\nlog_level = debug\n' > "$tmp/m4.ini"
    "$VPAD" --config "$tmp/m4.ini" >"$tmp/m4a.log" 2>&1 &
    m4a=$!
    sleep 0.5
    "$FAKE_SRC" --ff --name "vpad FFSource" --duration 10 --press-at 99 \
        >"$tmp/fakeff.log" 2>&1 &
    fakeff=$!
    if ! wait_log "$tmp/m4a.log" "bound to source 'vpad FFSource'" 20; then
        bad "FF chain needs the fake source bound; log: $(cat "$tmp/m4a.log")"
    fi
    # The fake source may not land in slot 1 on hosts with a real joystick
    # already bound: target the pad it actually bound to.
    ffslot=$(sed -n "s/.*slot \\([0-9][0-9]*\\) bound to source 'vpad FFSource'.*/\\1/p" \
        "$tmp/m4a.log" | head -1)
    if "$FAKE_SRC" --send-ff "vpad Slot $ffslot" >"$tmp/sendff.log" 2>&1; then
        ok "FF uploads from an app are answered through the bridge"
    else
        bad "FF uploads from an app are answered through the bridge; out: $(cat "$tmp/sendff.log") log: $(cat "$tmp/m4a.log")"
    fi
    if wait_log "$tmp/fakeff.log" "ff upload type=0x50" 10; then
        ok "bridge maps uploads to the physical source and forwards plays"
    else
        bad "bridge maps uploads to the physical source and forwards plays; log: $(cat "$tmp/fakeff.log")"
    fi
    kill -TERM "$m4a" 2>/dev/null
    wait "$fakeff" 2>/dev/null
    wait "$m4a" 2>/dev/null
    # Constant + rumble both arrive at the source as FF_RUMBLE uploads
    # (the pad advertises FF_CONSTANT and the bridge converts it; spring
    # never left the kernel).
    if grep -qF "ff-stats uploads=2" "$tmp/fakeff.log"; then
        ok "bridge uploaded exactly the two representable effects"
    else
        bad "bridge uploaded exactly the two representable effects; log: $(cat "$tmp/fakeff.log")"
    fi
    if grep -qF "ff play code=" "$tmp/fakeff.log"; then
        ok "bridge forwards effect plays to the physical source"
    else
        bad "bridge forwards effect plays to the physical source; log: $(cat "$tmp/fakeff.log")"
    fi

    # --- M5 binding policies ----------------------------------------------------
    # sticky: a reconnecting unit (same --phys canonical key) reclaims the
    # slot it had this run. Slot numbers are parsed from the daemon log so
    # a real attached joystick occupying a low slot cannot break the
    # comparison: the reconnect must land on the OLD slot, not the lowest
    # free one (which is what first-free would hand out).
    printf '[general]\nslots = 4\nsocket = none\nauto_bind = sticky\n' \
        > "$tmp/m5sticky.ini"
    "$VPAD" --config "$tmp/m5sticky.ini" >"$tmp/m5a.log" 2>&1 &
    m5a=$!
    sleep 0.5
    "$FAKE_SRC" --name "vpad Sticky A" --phys vpadm5keyA \
        --duration 20 --press-at 99 >"$tmp/fake5a.log" 2>&1 &
    fake5a=$!
    if ! wait_log "$tmp/m5a.log" "bound to source 'vpad Sticky A'" 20; then
        bad "sticky: daemon must bind the first fake source; log: $(cat "$tmp/m5a.log")"
    fi
    "$FAKE_SRC" --name "vpad Sticky B" --phys vpadm5keyB \
        --duration 20 --press-at 99 >"$tmp/fake5b.log" 2>&1 &
    fake5b=$!
    if ! wait_log "$tmp/m5a.log" "bound to source 'vpad Sticky B'" 20; then
        bad "sticky: daemon must bind the second fake source; log: $(cat "$tmp/m5a.log")"
    fi
    slot_a=$(sed -n "s/.*slot \\([0-9][0-9]*\\) bound to source 'vpad Sticky A'.*/\\1/p" \
        "$tmp/m5a.log" | head -1)
    slot_b=$(sed -n "s/.*slot \\([0-9][0-9]*\\) bound to source 'vpad Sticky B'.*/\\1/p" \
        "$tmp/m5a.log" | head -1)

    # Disconnect both: their slots free; A's (lower) slot stays free.
    kill -TERM "$fake5a" 2>/dev/null; wait "$fake5a" 2>/dev/null
    kill -TERM "$fake5b" 2>/dev/null; wait "$fake5b" 2>/dev/null
    if ! wait_log "$tmp/m5a.log" "released source 'vpad Sticky A'" 16 || \
       ! wait_log "$tmp/m5a.log" "released source 'vpad Sticky B'" 16; then
        bad "sticky: disconnects must release both slots; log: $(cat "$tmp/m5a.log")"
    fi

    # Reconnect B only: sticky reclaims slot_b; first-free would give the
    # free slot_a (< slot_b).
    "$FAKE_SRC" --name "vpad Sticky B2" --phys vpadm5keyB \
        --duration 6 --press-at 99 >"$tmp/fake5c.log" 2>&1 &
    fake5c=$!
    if wait_log "$tmp/m5a.log" "bound to source 'vpad Sticky B2'" 20 && \
       grep -qE "slot $slot_b bound to source 'vpad Sticky B2'" "$tmp/m5a.log" && \
       [ -n "$slot_a" ] && [ "$slot_a" -lt "$slot_b" ]; then
        ok "sticky reconnect reclaims the remembered slot"
    else
        bad "sticky reconnect reclaims the remembered slot (a=$slot_a b=$slot_b); log: $(cat "$tmp/m5a.log")"
    fi
    kill -TERM "$fake5c" 2>/dev/null; wait "$fake5c" 2>/dev/null
    kill -TERM "$m5a" 2>/dev/null; wait "$m5a" 2>/dev/null

    # `slot =` pin wins under first-free, and two units pinned to the same
    # slot: the late arrival is warned about and ignored. The pin targets
    # slot 4 so a real attached joystick cannot occupy it by accident.
    printf '[general]\nslots = 4\nsocket = none\n' > "$tmp/m5pin.ini"
    {
        printf '[device "path:vpadm5keyP"]\nslot = 4\n'
        printf '[device "path:vpadm5keyQ"]\nslot = 4\n'
    } >> "$tmp/m5pin.ini"
    "$VPAD" --config "$tmp/m5pin.ini" >"$tmp/m5b.log" 2>&1 &
    m5b=$!
    sleep 0.5
    "$FAKE_SRC" --name "vpad Pin P" --phys vpadm5keyP \
        --duration 14 --press-at 99 >"$tmp/fake5d.log" 2>&1 &
    fake5d=$!
    if wait_log "$tmp/m5b.log" "slot 4 bound to source 'vpad Pin P'" 20; then
        ok "device slot = pin overrides first-free placement"
    else
        bad "device slot = pin overrides first-free placement; log: $(cat "$tmp/m5b.log")"
    fi
    "$FAKE_SRC" --name "vpad Pin Q" --phys vpadm5keyQ \
        --duration 6 --press-at 99 >"$tmp/fake5e.log" 2>&1 &
    fake5e=$!
    if wait_log "$tmp/m5b.log" \
        "source 'vpad Pin Q' is pinned to an occupied slot: ignoring" 20; then
        ok "pin conflict with an occupied slot ignores the late arrival"
    else
        bad "pin conflict with an occupied slot ignores the late arrival; log: $(cat "$tmp/m5b.log")"
    fi
    kill -TERM "$fake5e" 2>/dev/null; wait "$fake5e" 2>/dev/null
    kill -TERM "$fake5d" 2>/dev/null; wait "$fake5d" 2>/dev/null
    kill -TERM "$m5b" 2>/dev/null; wait "$m5b" 2>/dev/null

    # Exhaustion: 5 sources for 4 slots -> the fifth warns and is ignored.
    printf '[general]\nslots = 4\nsocket = none\n' > "$tmp/m5full.ini"
    "$VPAD" --config "$tmp/m5full.ini" >"$tmp/m5c.log" 2>&1 &
    m5c=$!
    sleep 0.5
    m5fakes=""
    i5=1
    while [ "$i5" -le 5 ]; do
        "$FAKE_SRC" --name "vpad Full $i5" --phys "vpadm5full$i5" \
            --duration 12 --press-at 99 >"$tmp/fake5f$i5.log" 2>&1 &
        m5fakes="$m5fakes $!"
        i5=$((i5 + 1))
        sleep 0.7
    done
    if wait_log "$tmp/m5c.log" "no free slot for source 'vpad Full" 30; then
        # Host-agnostic: with a real joystick around, any of the five may
        # be the rejected one; what must hold is that the rejected fake
        # never got bound.
        rej=$(grep -oE "no free slot for source 'vpad Full [0-9]'" \
            "$tmp/m5c.log" | head -1 | sed -E 's/.*Full ([0-9]+).*/\1/')
        if [ -n "$rej" ] && \
           ! grep -qE "slot [0-9]+ bound to source 'vpad Full $rej'" "$tmp/m5c.log"; then
            ok "slot exhaustion warns and ignores the extra source"
        else
            bad "slot exhaustion warns and ignores the extra source; log: $(cat "$tmp/m5c.log")"
        fi
    else
        bad "slot exhaustion warns and ignores the extra source; log: $(cat "$tmp/m5c.log")"
    fi
    for f5 in $m5fakes; do kill -TERM "$f5" 2>/dev/null; wait "$f5" 2>/dev/null; done
    kill -TERM "$m5c" 2>/dev/null; wait "$m5c" 2>/dev/null

    # --- attach: write-side config editing --------------------------------------
    # A live fake source gives attach a controller to match.
    "$FAKE_SRC" --name "vpad CLI Attach Src" --phys vpadm5attach \
        --duration 25 --press-at 99 >"$tmp/fakeatt.log" 2>&1 &
    fakeatt=$!
    attkey=""
    i6=0
    while [ "$i6" -lt 30 ]; do
        attkey=$("$VPAD" discover --input-dir /dev/input 2>/dev/null | \
            grep -A6 "'vpad CLI Attach Src'" | \
            grep -oE 'identity key: path:vpadm5attach' | \
            sed -E 's/identity key: //')
        [ -n "$attkey" ] && break
        sleep 0.5
        i6=$((i6 + 1))
    done
    if [ -z "$attkey" ]; then
        bad "attach: fake source never became visible"
        kill -TERM "$fakeatt" 2>/dev/null; wait "$fakeatt" 2>/dev/null
    else
        printf '[general]\nslots = 4\nsocket = none\n\n[profile:attached]\nmatch = vidpid:1234:5678\na = BTN_SOUTH\n' \
            > "$tmp/att.ini"
        out=$("$VPAD" attach "$attkey" --profile attached \
            --config "$tmp/att.ini" 2>&1)
        rc=$?
        if [ "$rc" -eq 0 ] && grep -qF "[device \"$attkey\"]" "$tmp/att.ini" \
            && grep -qF "profile = attached" "$tmp/att.ini"; then
            ok "attach merges a device section the daemon loads"
        else
            bad "attach merges a device section the daemon loads (rc=$rc); output: $out; file: $(cat "$tmp/att.ini")"
        fi
        # Re-attach with a different profile: no confirmation -> refuse.
        if "$VPAD" --check-config --config "$tmp/att.ini" >/dev/null 2>&1; then
            ok "attach output parses as vpad config"
        else
            bad "attach output parses as vpad config"
        fi

        # The daemon honours the freshly written section.
        "$VPAD" --config "$tmp/att.ini" >"$tmp/attd.log" 2>&1 &
        attd=$!
        if wait_log "$tmp/attd.log" \
            "(profile 'attached': device section override)" 30; then
            ok "the daemon applies the attached profile at bind time"
        else
            bad "the daemon applies the attached profile at bind time; log: $(cat "$tmp/attd.log")"
        fi
        kill -TERM "$attd" 2>/dev/null; wait "$attd" 2>/dev/null

        # Re-attach with the same profile: no confirmation -> refuse.
        out=$("$VPAD" attach "$attkey" --profile attached \
            --config "$tmp/att.ini" </dev/null 2>&1)
        rc=$?
        if [ "$rc" -eq 1 ] && printf '%s' "$out" | \
            grep -qF "without confirmation"; then
            ok "attach re-run without --yes warns and leaves the file"
        else
            bad "attach re-run without --yes warns and leaves the file (rc=$rc); output: $out"
        fi
        if "$VPAD" attach "$attkey" --profile attached --yes \
            --config "$tmp/att.ini" >/dev/null 2>&1 && \
           grep -qF "profile = attached" "$tmp/att.ini"; then
            ok "attach --yes overwrites the existing section"
        else
            bad "attach --yes overwrites the existing section"
        fi
    fi
    kill -TERM "$fakeatt" 2>/dev/null; wait "$fakeatt" 2>/dev/null

    # --- map: the interactive wizard over the fake source ------------------------
    printf '[general]\nslots = 4\nsocket = none\n' > "$tmp/map.ini"

    # Happy path: the fake source presses one control per second in wizard
    # order; the wizard must consume all 22 and write profile + attach.
    "$FAKE_SRC" --name "vpad CLI Map Src" --phys vpadm5map \
        --duration 40 --press-at 99 --press-seq 1 \
        >"$tmp/fakemap.log" 2>&1 &
    fakemap=$!
    "$VPAD" map path:vpadm5map --profile mapprof --config "$tmp/map.ini" \
        --input-dir /dev/input --timeout 8 </dev/null >"$tmp/maprun.log" 2>&1
    rc=$?
    if [ "$rc" -eq 0 ] && grep -qF "[profile:mapprof]" "$tmp/map.ini" && \
       grep -qF "match = path:vpadm5map" "$tmp/map.ini" && \
       grep -qF "a = BTN_SOUTH" "$tmp/map.ini" && \
       grep -qF "guide = BTN_MODE" "$tmp/map.ini" && \
       grep -qF "left_x = ABS_X" "$tmp/map.ini" && \
       grep -qF "rt = ABS_RZ" "$tmp/map.ini" && \
       grep -qF "rt_button = BTN_TR2" "$tmp/map.ini" && \
       grep -qF "[device \"path:vpadm5map\"]" "$tmp/map.ini" && \
       grep -qF "profile = mapprof" "$tmp/map.ini"; then
        ok "map wizard writes a profile and attach from key presses"
    else
        bad "map wizard writes a profile and attach from key presses (rc=$rc); run log: $(cat "$tmp/maprun.log"); file: $(cat "$tmp/map.ini")"
    fi
    check "the wizard's generated config parses" 0 - \
        "$VPAD" --check-config --config "$tmp/map.ini"
    kill -TERM "$fakemap" 2>/dev/null; wait "$fakemap" 2>/dev/null

    # Hat D-pad: up/down share ABS_HAT0Y and left/right share ABS_HAT0X,
    # distinguished only by the value sign. The wizard must capture the
    # sign, record all four directions and render the polarity tokens.
    "$FAKE_SRC" --name "vpad CLI Map Hat" --phys vpadm5hatsrc \
        --duration 40 --press-at 99 --press-seq 1 --press-hat \
        >"$tmp/fakemaphat.log" 2>&1 &
    fakemaphat=$!
    "$VPAD" map path:vpadm5hatsrc --profile hatprof --config "$tmp/maphat.ini" \
        --input-dir /dev/input --timeout 8 </dev/null >"$tmp/maphatrun.log" 2>&1
    rc=$?
    if [ "$rc" -eq 0 ] && \
       grep -qF "dpad_up = ABS_HAT0Y:-1" "$tmp/maphat.ini" && \
       grep -qF "dpad_down = ABS_HAT0Y:1" "$tmp/maphat.ini" && \
       grep -qF "dpad_left = ABS_HAT0X:-1" "$tmp/maphat.ini" && \
       grep -qF "dpad_right = ABS_HAT0X:1" "$tmp/maphat.ini" && \
       ! grep -qF "already mapped" "$tmp/maphatrun.log"; then
        ok "map wizard captures the D-pad hat sign for all four directions"
    else
        bad "map wizard captures the D-pad hat sign for all four directions (rc=$rc); run log: $(cat "$tmp/maphatrun.log"); file: $(cat "$tmp/maphat.ini" 2>/dev/null)"
    fi
    check "the hat wizard's generated config parses" 0 - \
        "$VPAD" --check-config --config "$tmp/maphat.ini"
    kill -TERM "$fakemaphat" 2>/dev/null; wait "$fakemaphat" 2>/dev/null

    # Cancel: 'q' on stdin right away must abort and write nothing.
    "$FAKE_SRC" --name "vpad CLI Map Src" --phys vpadm5map \
        --duration 8 --press-at 99 --press-seq 1 \
        >"$tmp/fakemap2.log" 2>&1 &
    fakemap2=$!
    printf 'q\n' | "$VPAD" map path:vpadm5map --profile cancelprof \
        --config "$tmp/map2.ini" \
        --input-dir /dev/input --timeout 8 >"$tmp/mapcancel.log" 2>&1
    rc=$?
    if [ "$rc" -eq 1 ] && grep -qF "cancelled" "$tmp/mapcancel.log" && \
       [ ! -e "$tmp/map2.ini" ]; then
        ok "map wizard cancel writes nothing"
    else
        bad "map wizard cancel writes nothing (rc=$rc); log: $(cat "$tmp/mapcancel.log")"
    fi
    kill -TERM "$fakemap2" 2>/dev/null; wait "$fakemap2" 2>/dev/null

    # Rollback: 'b' at the first control must not skip it, and repeated
    # 'b' commands must both be handled. Finish the idle walk with 'n'
    # lines; the written profile then has only the match line.
    "$FAKE_SRC" --name "vpad CLI Map Back" --phys vpadm5back \
        --duration 8 --press-at 99 >"$tmp/fakemap4.log" 2>&1 &
    fakemap4=$!
    {
        printf 'b\n'
        printf 'b\n'
        i=0
        while [ "$i" -lt 23 ]; do
            printf 'n\n'
            i=$((i + 1))
        done
    } | "$VPAD" map path:vpadm5back --profile backprof \
        --config "$tmp/map4.ini" \
        --input-dir /dev/input --timeout 8 >"$tmp/mapback.log" 2>&1
    rc=$?
    if [ "$rc" -eq 0 ] && \
       [ "$(grep -cF 'already at the first control' "$tmp/mapback.log")" -ge 2 ] && \
       [ "$(grep -cF '[1/23]' "$tmp/mapback.log")" -ge 3 ] && \
       grep -qF "[profile:backprof]" "$tmp/map4.ini" && \
       ! grep -qF "a = " "$tmp/map4.ini"; then
        ok "map wizard back at the first control does not skip it"
    else
        bad "map wizard back at the first control does not skip it (rc=$rc); log: $(cat "$tmp/mapback.log"); file: $(cat "$tmp/map4.ini" 2>/dev/null)"
    fi
    kill -TERM "$fakemap4" 2>/dev/null; wait "$fakemap4" 2>/dev/null

    # Timeout: controller present, never pressed -> abort after --timeout.
    "$FAKE_SRC" --name "vpad CLI Map Idle" --phys vpadm5idle \
        --duration 8 --press-at 99 >"$tmp/fakemap3.log" 2>&1 &
    fakemap3=$!
    "$VPAD" map path:vpadm5idle --config "$tmp/map3.ini" \
        --input-dir /dev/input \
        --timeout 2 </dev/null >"$tmp/maptime.log" 2>&1
    rc=$?
    if [ "$rc" -eq 1 ] && grep -qF "no input within 2 s" "$tmp/maptime.log" \
       && [ ! -e "$tmp/map3.ini" ]; then
        ok "map wizard times out without key presses"
    else
        bad "map wizard times out without key presses (rc=$rc); log: $(cat "$tmp/maptime.log")"
    fi
    kill -TERM "$fakemap3" 2>/dev/null; wait "$fakemap3" 2>/dev/null

    # Map with the daemon running: the daemon holds the exclusive grab on
    # the fake source, `map` leases it through the query socket, and the
    # daemon re-grabs it when the wizard finishes (docs/ARCHITECTURE.md §4.6).
    printf '[general]\nslots = 4\nsocket = %s\nlog_level = debug\n' \
        "$tmp/mapsock.sock" > "$tmp/mapd.ini"
    "$VPAD" --config "$tmp/mapd.ini" >"$tmp/mapd.log" 2>&1 &
    mapd=$!
    sleep 0.5
    # The press sequence starts at 5 s so the daemon binds (and grabs)
    # before the wizard begins consuming presses.
    "$FAKE_SRC" --name "vpad CLI Map Lease" --phys vpadm5lease \
        --duration 60 --press-at 99 --press-seq 5 \
        >"$tmp/fakemaplease.log" 2>&1 &
    fakemaplease=$!
    if wait_log "$tmp/mapd.log" "bound to source 'vpad CLI Map Lease'" 20; then
        ok "daemon holds the map target before the wizard"
    else
        bad "daemon holds the map target before the wizard; log: $(cat "$tmp/mapd.log")"
    fi
    "$VPAD" map path:vpadm5lease --profile leaseprof \
        --config "$tmp/maplease.ini" --socket "$tmp/mapsock.sock" \
        --input-dir /dev/input --timeout 8 \
        </dev/null >"$tmp/mapleaserun.log" 2>&1
    rc=$?
    if [ "$rc" -eq 0 ] && \
       grep -qF "the vpad daemon released" "$tmp/mapleaserun.log" && \
       grep -qF "[profile:leaseprof]" "$tmp/maplease.ini" && \
       grep -qF "a = BTN_SOUTH" "$tmp/maplease.ini" && \
       grep -qF "guide = BTN_MODE" "$tmp/maplease.ini"; then
        ok "map wizard releases and re-grabs a daemon-held controller"
    else
        bad "map wizard releases and re-grabs a daemon-held controller (rc=$rc); run log: $(cat "$tmp/mapleaserun.log"); file: $(cat "$tmp/maplease.ini" 2>/dev/null)"
    fi
    if wait_log "$tmp/mapd.log" "re-grabbed source" 20; then
        ok "daemon re-grabs the controller after mapping"
    else
        bad "daemon re-grabs the controller after mapping; log: $(cat "$tmp/mapd.log")"
    fi
    # Without the daemon socket the same controller is a hard error.
    "$VPAD" map path:vpadm5lease --config "$tmp/mapleasefail.ini" \
        --socket none --input-dir /dev/input --timeout 2 \
        </dev/null >"$tmp/mapleasefail.log" 2>&1
    rc=$?
    if [ "$rc" -eq 1 ] && \
       grep -qF "held exclusively by another process" "$tmp/mapleasefail.log" && \
       [ ! -e "$tmp/mapleasefail.ini" ]; then
        ok "map without the daemon socket reports the exclusive holder"
    else
        bad "map without the daemon socket reports the exclusive holder (rc=$rc); log: $(cat "$tmp/mapleasefail.log")"
    fi
    term_pid "$mapd"
    kill -TERM "$fakemaplease" 2>/dev/null; wait "$fakemaplease" 2>/dev/null

    # --- sink = kernel: fallback when the module is absent ----------------------
    printf '[general]\nslots = 1\nsocket = none\nsink = kernel\nsink_path = %s/no-such-vpad-ctl\n' \
        "$tmp" > "$tmp/sinkfb.ini"
    "$VPAD" --config "$tmp/sinkfb.ini" >"$tmp/sinkfb.log" 2>&1 &
    sinkfb=$!
    if wait_log "$tmp/sinkfb.log" "falling back to uinput" 20 && \
       wait_log "$tmp/sinkfb.log" "created virtual pad 'vpad Slot 1'" 20; then
        ok "sink = kernel falls back to uinput when the node is missing"
    else
        bad "sink = kernel falls back to uinput when the node is missing; log: $(cat "$tmp/sinkfb.log")"
    fi
    kill -TERM "$sinkfb" 2>/dev/null; wait "$sinkfb" 2>/dev/null

    # --- vpad-sink-ctl: the module query/cleanup tool --------------------------
    SINK_CTL=${VPAD_SINK_CTL_BIN:-}
    if [ -z "$SINK_CTL" ] || [ ! -x "$SINK_CTL" ]; then
        skip "vpad-sink-ctl rejects bad usage clearly" "needs VPAD_SINK_CTL_BIN"
        skip "vpad-sink-ctl reports a failed exchange clearly" "needs VPAD_SINK_CTL_BIN"
    else
        check "vpad-sink-ctl rejects bad usage clearly" 1 "usage:" "$SINK_CTL"
        check "vpad-sink-ctl rejects an invalid slot" 1 "invalid slot" \
            "$SINK_CTL" --path /dev/null query 0
        check "vpad-sink-ctl reports a failed exchange clearly" 1 "failed" \
            "$SINK_CTL" --path /dev/null query 1
    fi

    # --- sink = kernel: persistence through the loaded vpad_ctl module ---------
    # Pads created through the module are persistent by design: they live
    # until DESTROY or rmmod. So this block first destroys stale pads a
    # previous run may have left (they would poison every later name-based
    # test, including the SDL probe suite) and destroys everything it
    # created again on the way out. Kernel-sink pads have no sysfs parent
    # device (no device/uevent), so the persistence handle is the module's
    # QUERY birth time through vpad-sink-ctl, not a ctime.
    SINK_CTL=${VPAD_SINK_CTL_BIN:-}
    if [ ! -e /dev/vpad-ctl ] || [ ! -r /dev/vpad-ctl ] || [ ! -w /dev/vpad-ctl ]; then
        skip "sink = kernel creates the pad through vpad_ctl" \
            "needs the loaded vpad_ctl module and an accessible /dev/vpad-ctl"
        skip "sink = kernel keeps pads alive across a daemon restart" \
            "needs the loaded vpad_ctl module and an accessible /dev/vpad-ctl"
        skip "the restarted daemon re-adopts the persistent pad" \
            "needs the loaded vpad_ctl module and an accessible /dev/vpad-ctl"
        skip "kernel-sink daemon binds the FF-capable source" \
            "needs the loaded vpad_ctl module and an accessible /dev/vpad-ctl"
        skip "sink = kernel forwards FF through the vpad_ctl module" \
            "needs the loaded vpad_ctl module and an accessible /dev/vpad-ctl"
    elif [ -z "$SINK_CTL" ] || [ ! -x "$SINK_CTL" ]; then
        skip "sink = kernel creates the pad through vpad_ctl" \
            "needs the vpad-sink-ctl test tool (VPAD_SINK_CTL_BIN)"
        skip "sink = kernel keeps pads alive across a daemon restart" \
            "needs the vpad-sink-ctl test tool (VPAD_SINK_CTL_BIN)"
        skip "the restarted daemon re-adopts the persistent pad" \
            "needs the vpad-sink-ctl test tool (VPAD_SINK_CTL_BIN)"
        skip "kernel-sink daemon binds the FF-capable source" \
            "needs the vpad-sink-ctl test tool (VPAD_SINK_CTL_BIN)"
        skip "sink = kernel forwards FF through the vpad_ctl module" \
            "needs the vpad-sink-ctl test tool (VPAD_SINK_CTL_BIN)"
    else
        sink_ctl() { "$SINK_CTL" --path /dev/vpad-ctl "$@" 2>&1; }
        sink_birth() {
            sink_ctl query "$1" | sed -n 's/.*birth_ms=\([0-9][0-9]*\).*/\1/p'
        }

        # Pre-clean: pads from an earlier run would make CREATE re-adopt
        # instead of create and collide with every name-based lookup.
        sink_ctl destroy 1 >/dev/null
        ksink=1
        if sink_ctl query 1 | grep -q "present"; then
            bad "kernel-sink tests cannot start: slot 1 still holds a pad after DESTROY"
            ksink=0
        fi

        if [ "$ksink" -eq 1 ]; then
            printf '[general]\nslots = 1\nsocket = none\nsink = kernel\n' \
                > "$tmp/sinkk.ini"
            "$VPAD" --config "$tmp/sinkk.ini" >"$tmp/sinkk1.log" 2>&1 &
            sinkk1=$!
            if wait_log "$tmp/sinkk1.log" "created virtual pad 'vpad Slot 1'" 20; then
                ok "sink = kernel creates the pad through vpad_ctl"
            else
                bad "sink = kernel creates the pad through vpad_ctl; log: $(cat "$tmp/sinkk1.log")"
                ksink=0
            fi
            birth1=$(sink_birth 1)

            # Restart the daemon: the pad (and its creation time) survive.
            term_pid "$sinkk1" \
                || bad "the kernel-sink daemon wedged in the kernel (module crash?); a reboot is needed to clear it"
            sleep 0.5
            birth2=$(sink_birth 1)
            if [ "$ksink" -eq 1 ] && [ -n "$birth1" ] && [ "$birth1" = "$birth2" ]; then
                ok "sink = kernel keeps pads alive across a daemon restart"
            else
                bad "sink = kernel keeps pads alive across a daemon restart (QUERY birth: '$birth1' -> '$birth2')"
                ksink=0
            fi

            if [ "$ksink" -eq 1 ]; then
                "$VPAD" --config "$tmp/sinkk.ini" >"$tmp/sinkk2.log" 2>&1 &
                sinkk2=$!
                if wait_log "$tmp/sinkk2.log" "re-adopted persistent virtual pad 'vpad Slot 1'" 20; then
                    ok "the restarted daemon re-adopts the persistent pad"
                else
                    bad "the restarted daemon re-adopts the persistent pad; log: $(cat "$tmp/sinkk2.log")"
                    ksink=0
                fi
            fi

            # FF over the module: a fake FF-capable source binds to the
            # pad, then an app-side upload must round-trip: the kernel
            # accepts it on the pad, queues an FF_REQUEST, the daemon
            # forwards it, and the physical source carries out the
            # EVIOCSFF. The fake source prints its ff-stats only when it
            # exits normally (duration), so wait for that, not for a kill.
            if [ "$ksink" -eq 1 ]; then
                "$FAKE_SRC" --ff --name "vpad KSinkFF" --phys vpadm5ksinkff \
                    --duration 12 --press-at 99999999 >"$tmp/ksff.log" 2>&1 &
                ksff=$!
                if wait_log_re "$tmp/sinkk2.log" \
                    "source 'vpad KSinkFF'.*bound to slot 1" 30; then
                    ok "kernel-sink daemon binds the FF-capable source"
                else
                    bad "kernel-sink daemon binds the FF-capable source; log: $(cat "$tmp/sinkk2.log")"
                    ksff=""
                fi
                if [ -n "$ksff" ] && \
                   "$FAKE_SRC" --send-ff "vpad Slot 1" >"$tmp/ksffsend.log" 2>&1; then
                    if wait_log "$tmp/ksff.log" "ff upload type=0x50" 40; then
                        ok "sink = kernel forwards FF through the vpad_ctl module"
                    else
                        bad "sink = kernel forwards FF through the vpad_ctl module; send: $(cat "$tmp/ksffsend.log"); source: $(cat "$tmp/ksff.log")"
                    fi
                else
                    bad "sink = kernel forwards FF through the vpad_ctl module; send: $(cat "$tmp/ksffsend.log" 2>/dev/null)"
                fi
                if [ -n "$ksff" ]; then
                    term_pid "$sinkk2" \
                        || bad "the restarted kernel-sink daemon wedged in the kernel; a reboot is needed to clear it"
                    wait "$ksff" 2>/dev/null   # bounded by --duration
                    if ! grep -qF "ff-stats uploads=2" "$tmp/ksff.log"; then
                        bad "kernel-sink FF bridge uploaded exactly the two representable effects; source: $(cat "$tmp/ksff.log")"
                    fi
                fi
            fi
        fi

        # Leave no persistent pad behind: everything after this block
        # (probe tests included) finds pads by name.
        sink_ctl destroy 1 >/dev/null
        if sink_ctl query 1 | grep -q "present"; then
            bad "kernel-sink cleanup failed: slot 1 still holds a pad; later name-based tests may see a stale 'vpad Slot 1'"
        fi
    fi
fi

# --- packaging: udev rules, systemd user unit, sysusers ------------------------
if [ -n "$REPO_DIR" ] && [ -r "$REPO_DIR/packaging/99-vpad.rules" ]; then
    if grep -qF 'ATTRS{name}=="vpad Slot *"' "$REPO_DIR/packaging/99-vpad.rules" && \
       grep -qF 'ENV{ID_INPUT_JOYSTICK}="1"' "$REPO_DIR/packaging/99-vpad.rules"; then
        ok "packaging/99-vpad.rules classifies vpad pads as joysticks"
    else
        bad "packaging/99-vpad.rules content unexpected"
    fi
    if grep -qF 'KERNEL=="uinput", GROUP="vpad", MODE="0660"' \
        "$REPO_DIR/packaging/99-vpad.rules"; then
        ok "packaging/99-vpad.rules grants the vpad group access to /dev/uinput"
    else
        bad "packaging/99-vpad.rules missing the /dev/uinput group rule"
    fi
else
    skip "packaging/99-vpad.rules classifies vpad pads as joysticks" \
        "rule file not found"
    skip "packaging/99-vpad.rules grants the vpad group access to /dev/uinput" \
        "rule file not found"
fi

if [ -n "$REPO_DIR" ] && [ -r "$REPO_DIR/packaging/vpad.service" ]; then
    if grep -qF "Restart=always" "$REPO_DIR/packaging/vpad.service" && \
       grep -qF "ExecStart=/usr/local/bin/vpad" "$REPO_DIR/packaging/vpad.service"; then
        ok "packaging/vpad.service runs the daemon with Restart=always"
    else
        bad "packaging/vpad.service content unexpected"
    fi
else
    skip "packaging/vpad.service runs the daemon with Restart=always" \
        "unit file not found"
fi

if [ -n "$REPO_DIR" ] && [ -r "$REPO_DIR/packaging/vpad.sysusers" ]; then
    if grep -qF "g vpad" "$REPO_DIR/packaging/vpad.sysusers"; then
        ok "packaging/vpad.sysusers defines the vpad group"
    else
        bad "packaging/vpad.sysusers content unexpected"
    fi
else
    skip "packaging/vpad.sysusers defines the vpad group" \
        "sysusers file not found"
fi

# --- packaging: vpad-group-setup helper (static wiring) -----------------------
gs="$REPO_DIR/packaging/vpad-group-setup.sh"
if [ -n "$REPO_DIR" ] && [ -r "$gs" ]; then
    wiring=1
    grep -qF 'install -Dm755 packaging/vpad-group-setup.sh' \
        "$REPO_DIR/Makefile" || wiring=0
    grep -qF 'lib/vpad/vpad-group-setup.sh' "$REPO_DIR/Makefile" || wiring=0
    if grep -qF '/usr/lib/vpad/vpad-group-setup.sh' \
        "$REPO_DIR/packaging/build-deb.sh" && \
       grep -qF 'lib/vpad/vpad-group-setup.sh' "$REPO_DIR/packaging/vpad.spec" && \
       grep -qF '/usr/lib/vpad/vpad-group-setup.sh' \
        "$REPO_DIR/packaging/arch/vpad/vpad.install.in" && \
       grep -qF "install='vpad.install'" "$REPO_DIR/packaging/arch/vpad/PKGBUILD.in"; then
        :
    else
        wiring=0
    fi
    if [ "$wiring" -eq 1 ]; then
        ok "the group-setup helper is installed and called by deb, RPM and Arch"
    else
        bad "the group-setup helper is installed and called by deb, RPM and Arch"
    fi
else
    skip "the group-setup helper is installed and called by deb, RPM and Arch" \
        "helper script not found"
fi

# --- packaging: vpad-group-setup helper (behavior, faked syscalls) -------------
if [ -n "$REPO_DIR" ] && [ -r "$gs" ]; then
        gstmp="$tmp/group-setup"
    mkdir -p "$gstmp/fakebin"
    # Absolute path for the interpreter: one error-path test runs the
    # helper with a minimal PATH that has no 'sh' on it.
    gs_sh=$(command -v sh || echo /bin/sh)

    cat > "$gstmp/passwd" <<'EOF'
root:x:0:0:root:/root:/bin/bash
svc:x:999:999:service:/nonexistent:/bin/false
alice:x:1000:1000:Alice:/home/alice:/bin/bash
bob:x:1001:1001:Bob:/home/bob:/bin/sh
carol:x:1002:1002:Carol:/home/carol:/usr/sbin/nologin
nobody:x:65534:65534:nobody:/nonexistent:/usr/sbin/nologin
EOF

    # Fake getent: 'vpad' exists with alice already a member.
    cat > "$gstmp/fakebin/getent" <<'EOF'
#!/bin/sh
[ "$1" = group ] || exit 1
[ "$2" = vpad ] || exit 1
echo "vpad:x:900:alice"
EOF
    cat > "$gstmp/fakebin/groupadd" <<'EOF'
#!/bin/sh
exit 0
EOF
    cat > "$gstmp/fakebin/usermod" <<'EOF'
#!/bin/sh
echo "fake-usermod $*"
EOF
    chmod 755 "$gstmp/fakebin/getent" "$gstmp/fakebin/groupadd" \
        "$gstmp/fakebin/usermod"

    # SUDO_USER wins and is the only target.
    out=$(SUDO_USER=bob VPAD_PASSWD_FILE="$gstmp/passwd" \
        VPAD_GROUP_SETUP_DRY_RUN=1 PATH="$gstmp/fakebin:$PATH" \
        sh "$gs" 2>&1); rc=$?
    if [ "$rc" -eq 0 ] && printf '%s' "$out" | grep -qF \
        "dry-run: usermod -aG vpad bob"; then
        ok "group-setup adds SUDO_USER to the vpad group"
    else
        bad "group-setup adds SUDO_USER to the vpad group; output: $out"
    fi

    # No SUDO_USER: all human users except existing members, nologin and
    # nobody (bob yes; alice member already; svc/carol/nobody filtered).
    out=$(env -u SUDO_USER VPAD_PASSWD_FILE="$gstmp/passwd" \
        VPAD_GROUP_SETUP_DRY_RUN=1 PATH="$gstmp/fakebin:$PATH" \
        sh "$gs" 2>&1); rc=$?
    if [ "$rc" -eq 0 ] && printf '%s' "$out" | grep -qF \
        "dry-run: usermod -aG vpad bob" && \
       ! printf '%s' "$out" | grep -qF 'usermod -aG vpad alice' && \
       ! printf '%s' "$out" | grep -qF 'usermod -aG vpad svc' && \
       ! printf '%s' "$out" | grep -qF 'usermod -aG vpad carol' && \
       ! printf '%s' "$out" | grep -qF 'usermod -aG vpad nobody'; then
        ok "group-setup falls back to human users, skipping members/nologin/nobody"
    else
        bad "group-setup falls back to human users, skipping members/nologin/nobody; output: $out"
    fi

    # Error path: usermod fails -> warning, but the transaction succeeds.
    cat > "$gstmp/fakebin/usermod" <<'EOF'
#!/bin/sh
exit 1
EOF
    out=$(SUDO_USER=bob VPAD_PASSWD_FILE="$gstmp/passwd" PATH="$gstmp/fakebin:$PATH" \
        sh "$gs" 2>&1); rc=$?
    if [ "$rc" -eq 0 ] && printf '%s' "$out" | grep -qF \
        "usermod -aG vpad bob failed"; then
        ok "group-setup survives a failing usermod with a warning (exit 0)"
    else
        bad "group-setup survives a failing usermod with a warning (exit 0); rc=$rc output: $out"
    fi

    # Error path: no group and groupadd fails -> warning, exit 0.
    cat > "$gstmp/fakebin/getent" <<'EOF'
#!/bin/sh
exit 1
EOF
    cat > "$gstmp/fakebin/groupadd" <<'EOF'
#!/bin/sh
exit 1
EOF
    out=$(SUDO_USER=bob VPAD_PASSWD_FILE="$gstmp/passwd" PATH="$gstmp/fakebin:$PATH" \
        sh "$gs" 2>&1); rc=$?
    if [ "$rc" -eq 0 ] && printf '%s' "$out" | grep -qF "groupadd failed"; then
        ok "group-setup survives a missing group with a failing groupadd (exit 0)"
    else
        bad "group-setup survives a missing group with a failing groupadd (exit 0); rc=$rc output: $out"
    fi

    # Error path: usermod missing -> warning with the manual fallback.
    # fakebin-nomod is a full PATH (the fakes plus the awk/grep/tr the
    # helper itself needs) with no usermod anywhere on it.
    mkdir -p "$gstmp/fakebin-nomod"
    cp "$gstmp/fakebin/getent" "$gstmp/fakebin/groupadd" "$gstmp/fakebin-nomod/" 2>/dev/null
    cat > "$gstmp/fakebin-nomod/getent" <<'EOF'
#!/bin/sh
[ "$1" = group ] || exit 1
[ "$2" = vpad ] || exit 1
echo "vpad:x:900:"
EOF
    for cmd in awk grep tr; do
        src=$(command -v "$cmd") || src=""
        [ -n "$src" ] && ln -sf "$src" "$gstmp/fakebin-nomod/$cmd"
    done
    if [ -e "$gstmp/fakebin-nomod/awk" ] && [ -e "$gstmp/fakebin-nomod/grep" ] && \
       [ -e "$gstmp/fakebin-nomod/tr" ]; then
        out=$(env -u SUDO_USER VPAD_PASSWD_FILE="$gstmp/passwd" \
            PATH="$gstmp/fakebin-nomod" "$gs_sh" "$gs" 2>&1); rc=$?
        if [ "$rc" -eq 0 ] && printf '%s' "$out" | grep -qF "usermod not found"; then
            ok "group-setup warns when usermod is missing (exit 0)"
        else
            bad "group-setup warns when usermod is missing (exit 0); rc=$rc output: $out"
        fi
    else
        skip "group-setup warns when usermod is missing (exit 0)" \
            "awk/grep/tr not available to build a minimal PATH"
    fi
else
    skip "group-setup adds SUDO_USER to the vpad group" "helper script not found"
    skip "group-setup falls back to human users, skipping members/nologin/nobody" \
        "helper script not found"
    skip "group-setup survives a failing usermod with a warning (exit 0)" \
        "helper script not found"
    skip "group-setup survives a missing group with a failing groupadd (exit 0)" \
        "helper script not found"
    skip "group-setup warns when usermod is missing (exit 0)" "helper script not found"
fi

# --- install/uninstall round trip through DESTDIR -------------------------------
if [ -n "$REPO_DIR" ] && command -v make >/dev/null 2>&1; then
    stage="$tmp/stage"
    inst_ok=0
    if make -C "$REPO_DIR" install DESTDIR="$stage" PREFIX=/usr/local \
        >"$tmp/install.log" 2>&1 && \
       [ -x "$stage/usr/local/bin/vpad" ] && \
       [ -r "$stage/usr/local/etc/vpad/vpad.ini.example" ] && \
       [ -r "$stage/etc/udev/rules.d/99-vpad.rules" ] && \
       [ -r "$stage/usr/local/lib/systemd/user/vpad.service" ] && \
       [ -r "$stage/etc/sysusers.d/vpad.conf" ] && \
       [ -r "$stage/usr/local/lib/vpad/vpad-group-setup.sh" ] && \
       grep -q "skipping systemd-sysusers" "$tmp/install.log"; then
        ok "make install stages binary, config, udev rule, unit and sysusers"
        inst_ok=1
    else
        bad "make install stages binary, config, udev rule, unit and sysusers; log: $(cat "$tmp/install.log" 2>/dev/null)"
    fi
    if [ "$inst_ok" -eq 1 ] && \
       make -C "$REPO_DIR" uninstall DESTDIR="$stage" PREFIX=/usr/local \
        >/dev/null 2>&1 && \
       [ ! -e "$stage/usr/local/bin/vpad" ] && \
       [ ! -e "$stage/usr/local/etc/vpad/vpad.ini.example" ] && \
       [ ! -e "$stage/etc/udev/rules.d/99-vpad.rules" ] && \
       [ ! -e "$stage/usr/local/lib/systemd/user/vpad.service" ] && \
       [ ! -e "$stage/etc/sysusers.d/vpad.conf" ] && \
       [ ! -e "$stage/usr/local/lib/vpad/vpad-group-setup.sh" ]; then
        ok "make uninstall removes exactly what make install wrote"
    else
        bad "make uninstall removes exactly what make install wrote"
    fi
else
    skip "make install stages binary, config, udev rule, unit and sysusers" \
        "needs the repo dir and make"
    skip "make uninstall removes exactly what make install wrote" \
        "needs the repo dir and make"
fi

# --- udev retrigger covers the uinput node --------------------------------------
# /dev/uinput is a misc-subsystem device, so an input-only trigger never applies
# the 'vpad' group/0660 rule to it; install and package scripts must also
# retrigger the uinput node itself.
if [ -n "$REPO_DIR" ] && [ -r "$REPO_DIR/Makefile" ] && \
   [ -r "$REPO_DIR/packaging/vpad.spec" ] && [ -r "$REPO_DIR/packaging/build-deb.sh" ]; then
    trig_ok=1
    grep -qF "udevadm trigger --sysname-match=uinput" "$REPO_DIR/Makefile" || trig_ok=0
    grep -qF "udevadm trigger --sysname-match=uinput" "$REPO_DIR/packaging/vpad.spec" || trig_ok=0
    grep -qF "udevadm trigger --sysname-match=uinput" "$REPO_DIR/packaging/build-deb.sh" || trig_ok=0
    if [ "$trig_ok" -eq 1 ]; then
        ok "install and package scripts retrigger the uinput node"
    else
        bad "install or package scripts miss 'udevadm trigger --sysname-match=uinput'"
    fi
else
    skip "install and package scripts retrigger the uinput node" \
        "needs the repo dir, Makefile and packaging scripts"
fi

# --- path precedence -----------------------------------------------------------
mkdir -p "$XDG_CONFIG_HOME/vpad" "$HOME/.config/vpad"
printf '[general]\nslots = 3\n' > "$XDG_CONFIG_HOME/vpad/vpad.ini"
printf '[general]\nslots = 5\n' > "$HOME/.config/vpad/vpad.ini"
printf '[general]\nslots = 4\n' > "$tmp/env.ini"

check "XDG file found before HOME file" 0 "slots = 3" "$VPAD" --check-config

out=$(VPAD_CONFIG="$tmp/env.ini" "$VPAD" --check-config 2>&1)
rc=$?
if [ $rc -eq 0 ] && printf '%s' "$out" | grep -qF "slots = 4"; then
    ok "VPAD_CONFIG beats XDG"
else
    bad "VPAD_CONFIG beats XDG; rc=$rc out=$out"
fi

# VPAD_CONFIG pointing at a missing file must fail.
VPAD_CONFIG="$tmp/env-missing.ini"
out=$(VPAD_CONFIG="$tmp/env-missing.ini" "$VPAD" --check-config 2>&1)
rc=$?
if [ $rc -eq 1 ] && printf '%s' "$out" | grep -qF "env-missing.ini"; then
    ok "VPAD_CONFIG to missing file fails clearly"
else
    bad "VPAD_CONFIG to missing file fails clearly; rc=$rc out=$out"
fi

# HOME fallback when XDG dir has no vpad config.
rm -rf "$XDG_CONFIG_HOME/vpad"
check "HOME fallback used when XDG missing" 0 "slots = 5" "$VPAD" --check-config

# --- example config ------------------------------------------------------------
if [ -n "$EXAMPLE_INI" ] && [ -r "$EXAMPLE_INI" ]; then
    check "example config validates" 0 "slots = " \
        "$VPAD" --check-config --config "$EXAMPLE_INI"
else
    skip "example config validates" "example file not found"
fi

# --- user documentation (docs/USAGE.md, PLAN.md M5) -----------------------------
if [ -n "$REPO_DIR" ] && [ -r "$REPO_DIR/docs/USAGE.md" ]; then
    usage_md="$REPO_DIR/docs/USAGE.md"
    usage_missing=""
    for topic in discover list doctor attach map \
                 auto_bind grab_failed sink attach; do
        grep -qiF -- "$topic" "$usage_md" || usage_missing="$usage_missing $topic"
    done
    if [ -z "$usage_missing" ]; then
        ok "docs/USAGE.md documents every subcommand and config key"
    else
        bad "docs/USAGE.md documents every subcommand and config key;" \
            "missing:$usage_missing"
    fi
    if grep -qF "docs/USAGE.md" "$REPO_DIR/README.md"; then
        ok "README.md links to docs/USAGE.md"
    else
        bad "README.md links to docs/USAGE.md"
    fi
else
    skip "docs/USAGE.md documents every subcommand and config key" \
        "repo docs/USAGE.md not found"
    skip "README.md links to docs/USAGE.md" "repo docs/USAGE.md not found"
fi

# --- release version wiring -----------------------------------------------------
if [ -n "$REPO_DIR" ] && [ -r "$REPO_DIR/VERSION" ]; then
    want_version=$(sed -n '1p' "$REPO_DIR/VERSION")
    check "--version reports the VERSION file" 0 "vpad $want_version" \
        "$VPAD" --version
    check "toolchain guard rejects a missing compiler" 2 "Toolchain guard" \
        make -C "$REPO_DIR" CC=definitely-missing-gcc all
else
    skip "--version reports the VERSION file" "repo VERSION file not found"
    skip "toolchain guard rejects a missing compiler" "repo dir unavailable"
fi

# --- packaging scripts ----------------------------------------------------------
# Success paths build real packages with a scratch version into a temp
# output dir; they skip when the packaging tooling is absent. Error paths
# (invalid version) run without any tooling because validation happens
# first in every script.
if [ -n "$REPO_DIR" ]; then
    pkgout="$tmp/pkgout"

    check "build-dist.sh rejects an invalid version" 2 "invalid version" \
        sh "$REPO_DIR/packaging/build-dist.sh" "1..x"
    tarball=$(VPAD_OUT_DIR="$pkgout" \
        sh "$REPO_DIR/packaging/build-dist.sh" 0.0.1-test 2>/dev/null | \
        tail -n 1)
    if [ -n "$tarball" ] && [ -f "$tarball" ] && \
       tar -tzf "$tarball" 2>/dev/null | grep -q '^vpad-0.0.1-test/Makefile$'; then
        ok "build-dist.sh produces a versioned source tarball"
    else
        bad "build-dist.sh produces a versioned source tarball (out: $tarball)"
    fi

    check "build-deb.sh rejects an invalid version" 2 "invalid version" \
        sh "$REPO_DIR/packaging/build-deb.sh" "not a version"
    if command -v dpkg-deb >/dev/null 2>&1 || \
       { command -v ar >/dev/null 2>&1 && command -v tar >/dev/null 2>&1; }; then
        deblog="$tmp/build-deb.log"
        deb=$(VPAD_OUT_DIR="$pkgout" VPAD_PKG_BUILD_DIR="$tmp/pkgdeb" \
              sh "$REPO_DIR/packaging/build-deb.sh" 0.0.1-test 2>"$deblog" | \
              tail -n 1)
        if [ -n "$deb" ] && [ -f "$deb" ]; then
            ok "build-deb.sh produces a .deb"
            if command -v dpkg-deb >/dev/null 2>&1; then
                listing=$(dpkg-deb -c "$deb" 2>/dev/null)
                # --fsys-tarfile emits an uncompressed tar stream, so no
                # -z: let tar read the member from the plain stream.
                unit=$(dpkg-deb --fsys-tarfile "$deb" 2>/dev/null | \
                      tar -xO ./usr/lib/systemd/user/vpad.service 2>/dev/null)
            else
                mkdir -p "$tmp/debx"
                listing=$( (cd "$tmp/debx" && ar x "$deb" && \
                            tar -tzf data.tar.gz) 2>/dev/null)
                unit=$( (cd "$tmp/debx" && tar -xzO \
                        ./usr/lib/systemd/user/vpad.service < data.tar.gz) \
                        2>/dev/null)
            fi
            # Anchor on the path tail: `dpkg-deb -c` prefixes each line
            # with mode/owner/size, while the ar fallback's `tar -tzf`
            # lists bare paths; both end with ./usr/bin/vpad.
            if printf '%s' "$listing" | grep -q '\./usr/bin/vpad$' && \
               printf '%s' "$listing" | grep -q 'etc/vpad/vpad.ini.example' && \
               printf '%s' "$listing" | grep -q 'lib/systemd/user/vpad.service' && \
               printf '%s' "$listing" | grep -q 'lib/sysusers.d/vpad.conf' && \
               printf '%s' "$unit" | grep -q '^ExecStart=/usr/bin/vpad$'; then
                ok ".deb stages the /usr layout and fixes the unit ExecStart"
            else
                bad ".deb stages the /usr layout and fixes the unit ExecStart"
            fi
            if command -v dpkg-deb >/dev/null 2>&1; then
                rec=$(dpkg-deb -f "$deb" Recommends 2>/dev/null)
            else
                rec=$( (cd "$tmp/debx" && tar -xzO ./control < control.tar.gz) \
                       2>/dev/null )
            fi
            if printf '%s' "$rec" | grep -q 'vpad-dkms'; then
                ok "main .deb recommends vpad-dkms"
            else
                bad "main .deb recommends vpad-dkms (got: $rec)"
            fi
        else
            bad "build-deb.sh produces a .deb"
            tail -n 20 "$deblog" | sed 's/^/    build-deb: /'
        fi
    else
        skip "build-deb.sh produces a .deb" "no dpkg-deb and no ar fallback"
        skip ".deb stages the /usr layout and fixes the unit ExecStart" \
            "no dpkg-deb and no ar fallback"
        skip "main .deb recommends vpad-dkms" "no dpkg-deb and no ar fallback"
    fi

    # --- kernel module package (DKMS): vpad-dkms ---------------------------
    check "stage-kmod.sh rejects an invalid version" 2 "invalid version" \
        sh "$REPO_DIR/packaging/stage-kmod.sh" "not.a.version!" "$tmp/stage"
    check "stage-kmod.sh requires a version and an output dir" 2 "usage:" \
        sh "$REPO_DIR/packaging/stage-kmod.sh"
    check "build-kmod-deb.sh rejects an invalid version" 2 "invalid version" \
        sh "$REPO_DIR/packaging/build-kmod-deb.sh" "not a version"
    if command -v dpkg-deb >/dev/null 2>&1 || \
       { command -v ar >/dev/null 2>&1 && command -v tar >/dev/null 2>&1; }; then
        dkmslog="$tmp/build-kmod-deb.log"
        dkmsdeb=$(VPAD_OUT_DIR="$pkgout" \
            sh "$REPO_DIR/packaging/build-kmod-deb.sh" 0.0.1-test \
            2>"$dkmslog" | tail -n 1)
        if [ -n "$dkmsdeb" ] && [ -f "$dkmsdeb" ]; then
            ok "build-kmod-deb.sh produces a vpad-dkms .deb"
            if command -v dpkg-deb >/dev/null 2>&1; then
                kmodlisting=$(dpkg-deb -c "$dkmsdeb" 2>/dev/null)
                kconf=$(dpkg-deb --fsys-tarfile "$dkmsdeb" 2>/dev/null | \
                    tar -xO ./usr/src/vpad-0.0.1-test/dkms.conf 2>/dev/null)
                karch=$(dpkg-deb -f "$dkmsdeb" Architecture 2>/dev/null)
            else
                mkdir -p "$tmp/dkmsx"
                kmodlisting=$( (cd "$tmp/dkmsx" && ar x "$dkmsdeb" && \
                    tar -tzf data.tar.gz) 2>/dev/null)
                kconf=$( (cd "$tmp/dkmsx" && tar -xzO \
                    ./usr/src/vpad-0.0.1-test/dkms.conf < data.tar.gz) \
                    2>/dev/null)
                karch=$( (cd "$tmp/dkmsx" && tar -xzO ./control \
                    < control.tar.gz) 2>/dev/null | grep '^Architecture:') 
            fi
            if printf '%s' "$kmodlisting" | \
                   grep -q 'usr/src/vpad-0.0.1-test/vpad_ctl.c' && \
               printf '%s' "$kmodlisting" | \
                   grep -q 'usr/src/vpad-0.0.1-test/Makefile' && \
               printf '%s' "$kconf" | grep -q 'BUILT_MODULE_NAME\[0\]="vpad_ctl"' && \
               printf '%s' "$kconf" | grep -q 'PACKAGE_VERSION="0.0.1-test"'; then
                ok "vpad-dkms stages the module sources and dkms.conf"
            else
                bad "vpad-dkms stages the module sources and dkms.conf"
            fi
            if printf '%s' "$karch" | grep -q 'all'; then
                ok "vpad-dkms is architecture-independent"
            else
                bad "vpad-dkms is architecture-independent (got: $karch)"
            fi
        else
            bad "build-kmod-deb.sh produces a vpad-dkms .deb"
            tail -n 20 "$dkmslog" | sed 's/^/    build-kmod-deb: /'
        fi
    else
        skip "build-kmod-deb.sh produces a vpad-dkms .deb" \
            "no dpkg-deb and no ar fallback"
        skip "vpad-dkms stages the module sources and dkms.conf" \
            "no dpkg-deb and no ar fallback"
        skip "vpad-dkms is architecture-independent" \
            "no dpkg-deb and no ar fallback"
    fi

    check "build-rpm.sh rejects an invalid version" 2 "invalid version" \
        sh "$REPO_DIR/packaging/build-rpm.sh" "bad_version!"
    if command -v rpmbuild >/dev/null 2>&1; then
        rpmbuildlog="$tmp/build-rpm.log"
        rpm_file=$(VPAD_OUT_DIR="$pkgout" VPAD_RPM_NODEPS=1 \
            sh "$REPO_DIR/packaging/build-rpm.sh" 0.0.1-test 2>"$rpmbuildlog" | \
            head -n 1)
        if [ -n "$rpm_file" ] && [ -f "$rpm_file" ]; then
            ok "build-rpm.sh produces an RPM"
            if command -v rpm >/dev/null 2>&1; then
                listing=$(rpm -qlp "$rpm_file" 2>/dev/null)
                info=$(rpm -qiplp "$rpm_file" 2>/dev/null)
                if printf '%s' "$listing" | grep -q '^/usr/bin/vpad$' && \
                   printf '%s' "$listing" | grep -q '^/etc/vpad/vpad.ini.example$' && \
                   printf '%s' "$listing" | grep -q '^/usr/lib/systemd/user/vpad.service$' && \
                   printf '%s' "$info" | grep -q 'License.*MIT'; then
                    ok "RPM carries /usr layout, config and MIT license"
                else
                    bad "RPM carries /usr layout, config and MIT license"
                fi
            else
                skip "RPM carries /usr layout, config and MIT license" \
                    "rpm query tool unavailable"
            fi
            if command -v kmodtool >/dev/null 2>&1; then
                if ls "$pkgout"/akmod-vpad-*.rpm >/dev/null 2>&1 && \
                   ls "$pkgout"/kmod-vpad-*.rpm >/dev/null 2>&1; then
                    ok "build-rpm.sh produces the kernel module RPMs"
                    if command -v rpm >/dev/null 2>&1; then
                        kmodfiles=$(rpm -qlp "$pkgout"/akmod-vpad-*.rpm \
                            2>/dev/null)
                        if printf '%s' "$kmodfiles" | \
                           grep -q 'akmods/vpad-kmod-.*\.src\.rpm'; then
                            ok "akmod-vpad carries the akmods source RPM"
                        else
                            bad "akmod-vpad carries the akmods source RPM"
                        fi
                    else
                        skip "akmod-vpad carries the akmods source RPM" \
                            "rpm query tool unavailable"
                    fi
                else
                    bad "build-rpm.sh produces the kernel module RPMs"
                fi
            else
                skip "build-rpm.sh produces the kernel module RPMs" \
                    "kmodtool unavailable"
                skip "akmod-vpad carries the akmods source RPM" \
                    "kmodtool unavailable"
            fi
        else
            bad "build-rpm.sh produces an RPM"
            tail -n 30 "$rpmbuildlog" | sed 's/^/    build-rpm: /'
            skip "RPM carries /usr layout, config and MIT license" \
                "no RPM produced"
            skip "build-rpm.sh produces the kernel module RPMs" "no RPM produced"
            skip "akmod-vpad carries the akmods source RPM" "no RPM produced"
        fi
    else
        skip "build-rpm.sh produces an RPM" "rpmbuild unavailable"
        skip "build-rpm.sh produces the kernel module RPMs" "rpmbuild unavailable"
        skip "akmod-vpad carries the akmods source RPM" "rpmbuild unavailable"
    fi

    # --- Arch packages (makepkg) -------------------------------------------
    # List the members of a .pkg.tar.zst (bsdtar handles zstd; GNU tar
    # needs --zstd, and plain tar is the last resort).
    arch_list() {
        if command -v bsdtar >/dev/null 2>&1; then
            bsdtar -tf "$1" 2>/dev/null
        elif tar --zstd -tf "$1" >/dev/null 2>&1; then
            tar --zstd -tf "$1" 2>/dev/null
        else
            tar -tf "$1" 2>/dev/null
        fi
    }

    check "build-arch.sh rejects an invalid version" 2 "invalid version" \
        sh "$REPO_DIR/packaging/build-arch.sh" "not a version"
    if [ -r "$REPO_DIR/packaging/arch/vpad/PKGBUILD.in" ] && \
       [ -r "$REPO_DIR/packaging/arch/vpad-dkms/PKGBUILD.in" ]; then
        if grep -q '^pkgname=vpad$' "$REPO_DIR/packaging/arch/vpad/PKGBUILD.in" && \
           grep -q '^pkgver=@VPAD_VERSION@$' "$REPO_DIR/packaging/arch/vpad/PKGBUILD.in" && \
           grep -q 'PREFIX=/usr' "$REPO_DIR/packaging/arch/vpad/PKGBUILD.in" && \
           grep -q '^pkgname=vpad-dkms$' "$REPO_DIR/packaging/arch/vpad-dkms/PKGBUILD.in" && \
           grep -q "^depends=('dkms')$" "$REPO_DIR/packaging/arch/vpad-dkms/PKGBUILD.in"; then
            ok "Arch PKGBUILD templates define the daemon and dkms packages"
        else
            bad "Arch PKGBUILD templates define the daemon and dkms packages"
        fi
    else
        skip "Arch PKGBUILD templates define the daemon and dkms packages" \
            "packaging/arch templates not found"
    fi
    # makepkg refuses to run as root, so the build test only runs as a
    # normal user with makepkg present (e.g. the Arch release job).
    if command -v makepkg >/dev/null 2>&1 && [ "$(id -u)" -ne 0 ]; then
        archlog="$tmp/build-arch.log"
        VPAD_OUT_DIR="$pkgout" VPAD_ARCH_NODEPS=1 \
            sh "$REPO_DIR/packaging/build-arch.sh" 0.0.1-test \
            >"$archlog" 2>&1 || true
        vpkg=$(ls "$pkgout"/vpad-0.0.1-test-*.pkg.tar.zst 2>/dev/null | \
            head -n 1)
        dkpkg=$(ls "$pkgout"/vpad-dkms-0.0.1-test-*.pkg.tar.zst 2>/dev/null | \
            head -n 1)
        if [ -n "$vpkg" ] && [ -f "$vpkg" ] && [ -n "$dkpkg" ] && [ -f "$dkpkg" ]; then
            ok "build-arch.sh produces the Arch packages"
            vlist=$(arch_list "$vpkg")
            dlist=$(arch_list "$dkpkg")
            if printf '%s' "$vlist" | grep -q '^usr/bin/vpad$' && \
               printf '%s' "$vlist" | grep -q '^etc/vpad/vpad.ini.example$' && \
               printf '%s' "$vlist" | grep -q '^usr/lib/systemd/user/vpad.service$' && \
               printf '%s' "$dlist" | grep -q '^usr/src/vpad-0.0.1-test/vpad_ctl.c$' && \
               printf '%s' "$dlist" | grep -q '^usr/src/vpad-0.0.1-test/dkms.conf$'; then
                ok "Arch packages carry the /usr layout and the DKMS sources"
            else
                bad "Arch packages carry the /usr layout and the DKMS sources"
            fi
        else
            bad "build-arch.sh produces the Arch packages"
            tail -n 30 "$archlog" | sed 's/^/    build-arch: /'
        fi
    else
        skip "build-arch.sh produces the Arch packages" "makepkg unavailable or running as root"
        skip "Arch packages carry the /usr layout and the DKMS sources" \
            "makepkg unavailable or running as root"
    fi
else
    skip "build-dist.sh rejects an invalid version" "repo dir unavailable"
    skip "build-dist.sh produces a versioned source tarball" \
        "repo dir unavailable"
    skip "build-deb.sh rejects an invalid version" "repo dir unavailable"
    skip "build-deb.sh produces a .deb" "repo dir unavailable"
    skip ".deb stages the /usr layout and fixes the unit ExecStart" \
        "repo dir unavailable"
    skip "main .deb recommends vpad-dkms" "repo dir unavailable"
    skip "stage-kmod.sh rejects an invalid version" "repo dir unavailable"
    skip "stage-kmod.sh requires a version and an output dir" \
        "repo dir unavailable"
    skip "build-kmod-deb.sh rejects an invalid version" "repo dir unavailable"
    skip "build-kmod-deb.sh produces a vpad-dkms .deb" "repo dir unavailable"
    skip "vpad-dkms stages the module sources and dkms.conf" \
        "repo dir unavailable"
    skip "vpad-dkms is architecture-independent" "repo dir unavailable"
    skip "build-rpm.sh rejects an invalid version" "repo dir unavailable"
    skip "build-rpm.sh produces an RPM" "repo dir unavailable"
    skip "RPM carries /usr layout, config and MIT license" \
        "repo dir unavailable"
    skip "build-rpm.sh produces the kernel module RPMs" "repo dir unavailable"
    skip "akmod-vpad carries the akmods source RPM" "repo dir unavailable"
    skip "build-arch.sh rejects an invalid version" "repo dir unavailable"
    skip "Arch PKGBUILD templates define the daemon and dkms packages" \
        "repo dir unavailable"
    skip "build-arch.sh produces the Arch packages" "repo dir unavailable"
    skip "Arch packages carry the /usr layout and the DKMS sources" \
        "repo dir unavailable"
fi

echo "SUMMARY ran=$ran passed=$passed skipped=$skipped failed=$failed"
[ "$failed" -eq 0 ]
