#!/bin/sh
# run_tests.sh - vpad test harness entry point (invoked by `make test`).
#
# Components:
#   1. unit tests          (build/bin/vpad-tests)
#   2. CLI integration     (tests/run_cli_tests.sh)
#   3. SDL3 probe tests    (tests/run_probe_tests.sh; skips with exit 77
#                           when the probe binary was not built because
#                           SDL3 is unavailable)
#
# Every component prints one machine-readable line:
#   SUMMARY ran=N passed=N skipped=N failed=N
# Exit code 77 from a component counts as "environment unavailable" and is
# recorded as one skip, never as a failure.

set -u

fail=0

VPAD_BIN=${VPAD_BIN:?VPAD_BIN must be set}
VPAD_TESTS_BIN=${VPAD_TESTS_BIN:?VPAD_TESTS_BIN must be set}
VPAD_PROBE_BIN=${VPAD_PROBE_BIN:-}
VPAD_REPO_DIR=${VPAD_REPO_DIR:-$(dirname "$0")/..}
TESTS_DIR=$(dirname "$0")

tmp_out=$(mktemp /tmp/opencode/vpad-run.XXXXXX 2>/dev/null || \
          mktemp /tmp/vpad-run.XXXXXX)

component_summaries=""

run_component() {
    name=$1
    shift
    echo "== $name =="
    "$@" >"$tmp_out" 2>&1
    rc=$?
    cat "$tmp_out"
    grep '^SUMMARY' "$tmp_out" >"$tmp_out.sum" || true
    if [ -s "$tmp_out.sum" ]; then
        component_summaries="$component_summaries$(cat "$tmp_out.sum")
"
    fi
    if [ $rc -eq 77 ]; then
        echo "-- $name: SKIPPED (environment unavailable)"
        if ! grep -q '^SUMMARY' "$tmp_out"; then
            component_summaries="$component_summaries SUMMARY ran=1 passed=0 skipped=1 failed=0
"
        fi
    elif [ $rc -ne 0 ]; then
        echo "-- $name: FAILED (exit $rc)"
        if ! grep -q '^SUMMARY' "$tmp_out"; then
            component_summaries="$component_summaries SUMMARY ran=1 passed=0 skipped=0 failed=1
"
        fi
        fail=1
    else
        echo "-- $name: ok"
    fi
}

run_component "unit tests" "$VPAD_TESTS_BIN"
run_component "cli tests" sh "$TESTS_DIR/run_cli_tests.sh" \
    "$VPAD_BIN" "$VPAD_REPO_DIR/packaging/vpad.ini.example" "$VPAD_REPO_DIR"
run_component "probe tests" sh "$TESTS_DIR/run_probe_tests.sh" \
    "$VPAD_PROBE_BIN" "$VPAD_BIN"

rm -f "$tmp_out" "$tmp_out.sum"

total=$(printf '%s' "$component_summaries" | awk '
    /^SUMMARY/ {
        for (i = 2; i <= NF; i++) {
            split($i, kv, "=")
            if (kv[1] == "ran") ran += kv[2]
            if (kv[1] == "passed") passed += kv[2]
            if (kv[1] == "skipped") skipped += kv[2]
            if (kv[1] == "failed") failed += kv[2]
        }
    }
    END { printf "ran=%d passed=%d skipped=%d failed=%d", ran, passed, skipped, failed }')

echo "TOTAL $total"

failed_count=$(printf '%s' "$total" | sed 's/.*failed=//')
if [ "$failed_count" -ne 0 ]; then
    fail=1
fi

exit $fail
