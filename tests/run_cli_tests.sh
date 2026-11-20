#!/bin/sh
# run_cli_tests.sh - black-box tests for the `vpad` CLI (M0 scope).
# Usage: sh run_cli_tests.sh <vpad-binary> <example-ini-path>
#
# Deterministic: HOME/XDG_CONFIG_HOME/VPAD_CONFIG are pointed into a
# throwaway temp dir. Prints one SUMMARY line.

set -u

VPAD=${1:?usage: run_cli_tests.sh <vpad-binary> <example-ini>}
EXAMPLE_INI=${2:-}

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
check "no-args runtime reports not-implemented" 1 "not implemented" "$VPAD"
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
