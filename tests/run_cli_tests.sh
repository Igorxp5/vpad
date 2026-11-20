#!/bin/sh
# run_cli_tests.sh - black-box tests for the `vpad` CLI (M0-M2 scope).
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
check "--version exits 0" 0 "v-pad" "$VPAD" --version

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

printf '[general]\nslots = 1\n[slot1]\nprofile = missing\n' > "$tmp/prof.ini"
check "undefined profile reference fails" 1 "no matching [profile:missing]" \
    "$VPAD" --check-config --config "$tmp/prof.ini"

printf '[general]\nslots = 1\nbogus_key = 7\n' > "$tmp/unknown.ini"
check "unknown key warns without failing" 0 "unknown key 'bogus_key'" \
    "$VPAD" --check-config --config "$tmp/unknown.ini"

# --- M1 runtime: virtual pad lifecycle ----------------------------------------
printf '[general]\nslots = 2\n' > "$tmp/two.ini"

if [ -w /dev/uinput ]; then have_uinput=1; else have_uinput=0; fi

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
        "destroyed virtual pad 'v-pad Slot 2'" \
        "$VPAD" --once --config "$tmp/two.ini"
    out=$("$VPAD" --once --config "$tmp/two.ini" 2>&1)
    if printf '%s' "$out" | grep -qF "created virtual pad 'v-pad Slot 1'" && \
       printf '%s' "$out" | grep -qF "created virtual pad 'v-pad Slot 2'" && \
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
       grep -qF "destroyed virtual pad 'v-pad Slot 2'" "$tmp/daemon.log"; then
        ok "SIGTERM shuts the daemon down cleanly (exit 0)"
    else
        bad "SIGTERM shuts the daemon down cleanly (exit 0); rc=$rc log: $(cat "$tmp/daemon.log")"
    fi
fi

# --- M2 runtime: physical source binding, disconnect and grab policy ----------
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
else
    printf '[general]\nslots = 1\nlog_level = debug\n' > "$tmp/m2.ini"

    # Hotplug add -> classification -> first-free bind -> forwarding ->
    # device destroyed -> release + neutral emit.
    "$VPAD" --config "$tmp/m2.ini" >"$tmp/m2a.log" 2>&1 &
    m2a=$!
    sleep 0.5
    "$FAKE_SRC" --name "vpad FakeSource Test" --duration 4 --press-at 1 \
        >"$tmp/fake1.log" 2>&1 &
    fake1=$!
    if wait_log "$tmp/m2a.log" "vpad FakeSource Test' bound to slot 1" 20; then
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
    if grep -qF "'v-pad Slot 1' bound" "$tmp/m2a.log"; then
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
    if ! wait_log "$tmp/m2b.log" "vpad GrabTarget' bound to slot 1" 20; then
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

    printf '[general]\nslots = 1\ngrab_failed = continue\n' > "$tmp/m2cont.ini"
    "$VPAD" --config "$tmp/m2cont.ini" >"$tmp/m2d.log" 2>&1 &
    m2d=$!
    if wait_log "$tmp/m2d.log" "continuing without exclusive access" 24 && \
       grep -qF "vpad GrabTarget' bound to slot 1" "$tmp/m2d.log"; then
        ok "grab_failed=continue reads a contended device"
    else
        bad "grab_failed=continue reads a contended device; log: $(cat "$tmp/m2d.log")"
    fi
    kill -TERM "$m2d" 2>/dev/null
    wait "$m2d" 2>/dev/null
    wait "$fake2" 2>/dev/null
    kill -TERM "$m2b" 2>/dev/null
    wait "$m2b" 2>/dev/null
fi

# --- M1 packaging: udev fallback rule ------------------------------------------
if [ -n "$REPO_DIR" ] && [ -r "$REPO_DIR/packaging/99-vpad.rules" ]; then
    if grep -qF 'ATTRS{name}=="v-pad Slot *"' "$REPO_DIR/packaging/99-vpad.rules" && \
       grep -qF 'ENV{ID_INPUT_JOYSTICK}="1"' "$REPO_DIR/packaging/99-vpad.rules"; then
        ok "packaging/99-vpad.rules classifies v-pad pads as joysticks"
    else
        bad "packaging/99-vpad.rules content unexpected"
    fi
else
    skip "packaging/99-vpad.rules classifies v-pad pads as joysticks" \
        "rule file not found"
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

echo "SUMMARY ran=$ran passed=$passed skipped=$skipped failed=$failed"
[ "$failed" -eq 0 ]
