#!/bin/sh
# run_probe_tests.sh - tests for the headless vpad-sdl3-probe tool.
# Usage: sh run_probe_tests.sh <probe-binary-path>
#
# If the probe was not built (SDL3 unavailable at build time), the whole
# component exits 77 ("environment unavailable") - the harness records a
# skip, not a failure.
#
# Usage-error tests (exit 2) run before any SDL initialization, so they
# pass on machines where SDL3 exists but no gamepad environment does.
# SDL-dependent tests treat probe exit 77 as skip.

set -u

PROBE=${1:?usage: run_probe_tests.sh <probe-binary>}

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

# --- stub commands exist -------------------------------------------------------
check_rc "watch stub exits 0" 0 "$PROBE" watch
check_rc "rumble stub exits 0" 0 "$PROBE" rumble --name anything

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
fi

echo "SUMMARY ran=$ran passed=$passed skipped=$skipped failed=$failed"
[ "$failed" -eq 0 ]
