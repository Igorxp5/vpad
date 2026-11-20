#!/bin/sh
# run_probe_tests.sh - tests for the headless vpad-sdl3-probe tool.
# Usage: sh run_probe_tests.sh <probe-binary-path> [vpad-binary-path]
#
# If the probe was not built (SDL3 unavailable at build time), the whole
# component exits 77 ("environment unavailable") - the harness records a
# skip, not a failure.
#
# Usage-error tests (exit 2) run before any SDL initialization, so they
# pass on machines where SDL3 exists but no gamepad environment does.
# SDL-dependent tests treat probe exit 77 as skip.
#
# If a vpad binary and a usable /dev/uinput exist, the pad-creation
# integration test starts the daemon and asserts SDL sees the created pad
# with the exact identity and the standard Xbox 360 mapping; the
# forwarding integration test adds a fake physical source and asserts SDL
# sees the forwarded changes; the rumble integration test drives SDL
# rumble through the daemon's FF bridge.

set -u

PROBE=${1:?usage: run_probe_tests.sh <probe-binary> [vpad-binary]}
VPAD=${2:-}

ran=0
passed=0
skipped=0
failed=0

ok() { ran=$((ran + 1)); passed=$((passed + 1)); echo "ok   $1"; }
bad() { ran=$((ran + 1)); failed=$((failed + 1)); echo "FAIL $1"; }
skip() { ran=$((ran + 1)); skipped=$((skipped + 1)); echo "SKIP $1: $2"; }

if [ -z "$PROBE" ] || [ ! -x "$PROBE" ]; then
    echo "SKIP probe tests: vpad-sdl3-probe not built (SDL3 unavailable)"
    echo "SUMMARY ran=1 passed=0 skipped=1 failed=0"
    exit 0
fi

check_rc() {
    desc=$1
    want=$2
    shift 2
    "$@" >/dev/null 2>&1
    rc=$?
    if [ "$rc" -eq "$want" ]; then
        ok "$desc"
    else
        bad "$desc (exit $rc, expected $want)"
    fi
}

# --- argument validation: exit 2 without touching SDL -------------------------
check_rc "no command exits 2" 2 "$PROBE"
check_rc "unknown command exits 2" 2 "$PROBE" bogus-command
check_rc "assert without checks exits 2" 2 "$PROBE" assert
check_rc "invalid --count exits 2" 2 "$PROBE" assert --count not-a-number
check_rc "info without target exits 2" 2 "$PROBE" info
check_rc "rumble without target exits 2" 2 "$PROBE" rumble
check_rc "unknown option exits 2" 2 "$PROBE" list --not-an-option
check_rc "missing option value exits 2" 2 "$PROBE" list --name

# --- argument validation for watch ------------------------------------------------
check_rc "watch invalid --expect-changes exits 2" 2 \
    "$PROBE" watch --expect-changes not-a-number
check_rc "watch invalid --duration exits 2" 2 "$PROBE" watch --duration -3

# --- rumble argument validation ---------------------------------------------------
check_rc "rumble invalid --strong exits 2" 2 \
    "$PROBE" rumble --name x --strong not-a-number
check_rc "rumble out-of-range --strong exits 2" 2 \
    "$PROBE" rumble --name x --strong 65536

# --- SDL-dependent commands ----------------------------------------------------
# If SDL3 cannot initialize (no install, no device access), the probe exits
# 77 and these tests skip.
"$PROBE" list >/dev/null 2>&1
rc=$?
if [ $rc -eq 77 ]; then
    skip "list" "SDL3 environment unavailable (exit 77)"
    skip "assert --count 0" "SDL3 environment unavailable (exit 77)"
    skip "assert name mismatch exits 1" "SDL3 environment unavailable (exit 77)"
    skip "info missing target name exits 1" "SDL3 environment unavailable (exit 77)"
else
    if [ $rc -eq 0 ]; then
        out=$("$PROBE" list 2>&1)
        if printf '%s' "$out" | grep -qF "gamepads:"; then
            ok "list enumerates gamepads"
        else
            bad "list enumerates gamepads; output: $out"
        fi
        out=$("$PROBE" list --json 2>&1)
        if printf '%s' "$out" | grep -qF '"gamepads"'; then
            ok "list --json emits valid JSON shape"
        else
            bad "list --json emits valid JSON shape; output: $out"
        fi
    else
        bad "list (exit $rc, expected 0 or 77)"
    fi

    # assert --count 0's verdict is environment-dependent (the host may
    # have real gamepads), so accept either 0 or 1 but never another code.
    "$PROBE" assert --count 0 >/dev/null 2>&1
    rc=$?
    if [ $rc -eq 0 ] || [ $rc -eq 1 ]; then
        ok "assert --count 0 returns a verdict (0 or 1)"
    else
        bad "assert --count 0 returned exit $rc"
    fi

    check_rc "assert unknown name fails with 1" 1 \
        "$PROBE" assert --name "no-such-pad-vpad-probe" --timeout 0
    check_rc "info unknown name fails with 1" 1 \
        "$PROBE" info --name "no-such-pad-vpad-probe"
    check_rc "rumble unknown name fails with 1" 1 \
        "$PROBE" rumble --name "no-such-pad-vpad-probe"
fi

# --- integration: daemon-created pad is a gamepad for SDL -----------------------
# Runs only with a built probe, a vpad binary and a usable /dev/uinput;
# otherwise it records a skip. The probe's own exit 77 (SDL environment
# unavailable) is also recorded as a skip.
# Hosts with a real joystick present: the daemon may bind it to the first
# free slot, so tests use extra slots and target the pad a fake source
# actually bound to (derived from the daemon log). socket = none keeps
# test daemons off the shared default query socket.
wait_bound_slot() {
    # wait_bound_slot <daemon-log> <source-name> -> prints the slot number
    wb_i=0
    while [ "$wb_i" -lt 40 ]; do
        wb_slot=$(sed -n \
            "s/.*slot \\([0-9][0-9]*\\) bound to source '$2'.*/\\1/p" \
            "$1" | head -1)
        if [ -n "$wb_slot" ]; then
            printf '%s\n' "$wb_slot"
            return 0
        fi
        sleep 0.5
        wb_i=$((wb_i + 1))
    done
    return 1
}

if [ -n "$VPAD" ] && [ -x "$VPAD" ] && [ -w /dev/uinput ]; then
    itmp=$(mktemp -d /tmp/opencode/vpad-probe-itest.XXXXXX 2>/dev/null || \
           mktemp -d /tmp/vpad-probe-itest.XXXXXX)
    printf '[general]\nslots = 1\nsocket = none\n' > "$itmp/one.ini"
    HOME="$itmp" XDG_CONFIG_HOME="$itmp" VPAD_CONFIG= \
        "$VPAD" --config "$itmp/one.ini" >"$itmp/daemon.log" 2>&1 &
    daemon_pid=$!
    "$PROBE" assert --name "vpad Slot 1" --vid 0x045e --pid 0x028e \
        --version 0x0114 --xbox-mapping --timeout 5 >"$itmp/assert.log" 2>&1
    rc=$?
    kill -TERM "$daemon_pid" 2>/dev/null
    wait "$daemon_pid" 2>/dev/null
    if [ "$rc" -eq 0 ]; then
        ok "daemon pad seen by SDL: name/identity/Xbox mapping assert passes"
    elif [ "$rc" -eq 77 ]; then
        skip "daemon pad seen by SDL" "SDL3 environment unavailable (exit 77)"
    else
        bad "daemon pad seen by SDL (exit $rc); daemon: $(cat "$itmp/daemon.log"); probe: $(cat "$itmp/assert.log")"
    fi
    rm -rf "$itmp"
else
    skip "daemon pad seen by SDL" \
        "needs the probe, the vpad binary and a writable /dev/uinput"
fi

# --- integration: forwarded physical events reach the pad through SDL -----------
# Daemon + fake physical source + probe watch: SDL must observe button/axis
# changes on 'vpad Slot 1' produced by the fake source through the daemon.
FAKE_SRC=${VPAD_FAKE_SOURCE_BIN:-}
if [ -n "$VPAD" ] && [ -x "$VPAD" ] && [ -w /dev/uinput ] && \
   [ -n "$FAKE_SRC" ] && [ -x "$FAKE_SRC" ]; then
    itmp=$(mktemp -d /tmp/opencode/vpad-probe-m2.XXXXXX 2>/dev/null || \
           mktemp -d /tmp/vpad-probe-m2.XXXXXX)
    printf '[general]\nslots = 4\nsocket = none\n' > "$itmp/one.ini"
    HOME="$itmp" XDG_CONFIG_HOME="$itmp" VPAD_CONFIG= \
        "$VPAD" --config "$itmp/one.ini" >"$itmp/daemon.log" 2>&1 &
    daemon_pid=$!
    # Wait for the virtual pad to appear, then inject physical events.
    "$PROBE" assert --name "vpad Slot 1" --timeout 5 >/dev/null 2>&1
    "$FAKE_SRC" --name "vpad ProbeSource" --duration 6 --press-at 2 \
        >"$itmp/fake.log" 2>&1 &
    fake_pid=$!
    wslot=$(wait_bound_slot "$itmp/daemon.log" "vpad ProbeSource")
    [ -n "$wslot" ] || wslot=1
    sleep 0.3
    "$PROBE" watch --name "vpad Slot $wslot" --duration 3 --expect-changes 4 \
        >"$itmp/watch.log" 2>&1
    rc=$?
    kill -TERM "$fake_pid" 2>/dev/null
    wait "$fake_pid" 2>/dev/null
    kill -TERM "$daemon_pid" 2>/dev/null
    wait "$daemon_pid" 2>/dev/null
    if [ "$rc" -eq 0 ]; then
        ok "SDL sees forwarded button/axis changes on the virtual pad"
    elif [ "$rc" -eq 77 ]; then
        skip "SDL sees forwarded changes" "SDL3 environment unavailable (exit 77)"
    else
        bad "SDL sees forwarded changes (exit $rc); daemon: $(cat "$itmp/daemon.log"); watch: $(cat "$itmp/watch.log")"
    fi
    rm -rf "$itmp"
else
    skip "SDL sees forwarded changes" \
        "needs the probe, the vpad binary, vpad-fake-source and a writable /dev/uinput"
fi

# --- integration: SDL rumble flows through the FF bridge -------------------------
# SDL uploads a rumble effect on the daemon's pad (EVIOCSFF); the daemon
# answers the kernel request, translates it and applies it to the bound
# FF-capable fake source, which services and logs it.
if [ -n "$VPAD" ] && [ -x "$VPAD" ] && [ -r /dev/uinput ] && [ -w /dev/uinput ] && \
   [ -n "$FAKE_SRC" ] && [ -x "$FAKE_SRC" ]; then
    itmp=$(mktemp -d /tmp/opencode/vpad-probe-m4.XXXXXX 2>/dev/null || \
           mktemp -d /tmp/vpad-probe-m4.XXXXXX)
    printf '[general]\nslots = 4\nsocket = none\n' > "$itmp/one.ini"
    HOME="$itmp" XDG_CONFIG_HOME="$itmp" VPAD_CONFIG= \
        "$VPAD" --config "$itmp/one.ini" >"$itmp/daemon.log" 2>&1 &
    daemon_pid=$!
    "$PROBE" assert --name "vpad Slot 1" --timeout 5 >/dev/null 2>&1
    "$FAKE_SRC" --ff --name "vpad RumbleSource" --duration 6 --press-at 99 \
        >"$itmp/fake.log" 2>&1 &
    fake_pid=$!
    rslot=$(wait_bound_slot "$itmp/daemon.log" "vpad RumbleSource")
    [ -n "$rslot" ] || rslot=1
    "$PROBE" rumble --name "vpad Slot $rslot" --strong 30000 --weak 10000 \
        --duration 300 >"$itmp/rumble.log" 2>&1
    rc=$?
    wait "$fake_pid" 2>/dev/null
    kill -TERM "$daemon_pid" 2>/dev/null
    wait "$daemon_pid" 2>/dev/null
    if [ "$rc" -eq 77 ]; then
        skip "SDL rumble on the pad reaches the source through the bridge" \
            "SDL3 environment unavailable (exit 77)"
    elif [ "$rc" -eq 0 ] && grep -qF "ff upload type=0x50" "$itmp/fake.log"; then
        ok "SDL rumble on the pad reaches the source through the bridge"
    else
        bad "SDL rumble on the pad reaches the source through the bridge (exit $rc); daemon: $(cat "$itmp/daemon.log"); rumble: $(cat "$itmp/rumble.log"); fake: $(cat "$itmp/fake.log")"
    fi
    rm -rf "$itmp"
else
    skip "SDL rumble on the pad reaches the source through the bridge" \
        "needs the probe, the vpad binary, vpad-fake-source and a readable+writable /dev/uinput"
fi

echo "SUMMARY ran=$ran passed=$passed skipped=$skipped failed=$failed"
[ "$failed" -eq 0 ]
