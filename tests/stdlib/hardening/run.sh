#!/bin/sh
# Sanitizer + strict-mode runner for the stdlib hardening regression tests.
#
# Usage: sh tests/stdlib/hardening/run.sh
# Builds hardening_invalid_state.cp and hardening_sanitizer_stress.cp with
# UBSan and AddressSanitizer (no-sanitizer build first), then runs each with a
# timeout and requires exit 0, empty stderr and a zero failure count.
set -u

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd) || exit 2
ROOT=$(CDPATH= cd -- "$DIR/../../.." && pwd) || exit 2
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
OUT=${HARDENING_OUT:-"$DIR/.run"}
BUILD_TIMEOUT=${HARDENING_BUILD_TIMEOUT:-30}
RUN_TIMEOUT=${HARDENING_RUN_TIMEOUT:-30}

PATH=/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin:$PATH
export PATH
mkdir -p "$OUT" || exit 2
if [ ! -x "$CPLUS" ]; then
    echo "error: C+ compiler missing: $CPLUS" >&2
    exit 2
fi
if ! command -v timeout >/dev/null 2>&1; then
    echo "error: 'timeout' utility not found; refusing unbounded tests" >&2
    exit 2
fi

passed=0
failed=0
for name in hardening_invalid_state hardening_sanitizer_stress; do
    for mode in none undefined address; do
        src="$ROOT/tests/stdlib/$name.cp"
        exe="$OUT/${name}_$mode"
        log="$OUT/${name}_$mode.log"
        timeout -k 5 "$BUILD_TIMEOUT" "$CPLUS" --sanitize="$mode" "$src" -o "$exe" \
            >"$log" 2>&1
        if [ $? -ne 0 ] || [ ! -x "$exe" ]; then
            echo "FAIL $name ($mode): build failed"
            failed=$((failed + 1))
            continue
        fi
        timeout -k 5 "$RUN_TIMEOUT" "$exe" >"$OUT/${name}_$mode.out" \
            2>"$OUT/${name}_$mode.err"
        rc=$?
        if [ "$rc" -ne 0 ] || [ -s "$OUT/${name}_$mode.err" ]; then
            echo "FAIL $name ($mode): exit $rc, stderr $(wc -c <"$OUT/${name}_$mode.err") bytes"
            failed=$((failed + 1))
            continue
        fi
        last=$(tail -1 "$OUT/${name}_$mode.out")
        case "$last" in
            *" 0") echo "ok   $name ($mode): $last"; passed=$((passed + 1)) ;;
            *) echo "FAIL $name ($mode): summary '$last'"; failed=$((failed + 1)) ;;
        esac
    done
done

echo "stdlib hardening runner: $passed passed, $failed failed"
[ "$failed" -eq 0 ]
