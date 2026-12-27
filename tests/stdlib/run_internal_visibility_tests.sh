#!/bin/sh
# Internal-scope visibility tests: build and run the programs that live in
# stdlib/ (the declaring directory of the 21 `internal` helpers) and assert
# their helper contracts.  Application code outside stdlib/ is rejected for
# those helpers by tests/compile_fail/vis_stdlib_*.cp.
#
# Usage: sh tests/stdlib/run_internal_visibility_tests.sh
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
OUT="$ROOT/build/internal-visibility-tests"
mkdir -p "$OUT"
cd "$ROOT" || exit 1

if [ ! -x "$CPLUS" ]; then
  echo "error: C+ compiler not found at $CPLUS (build with cmake --build build)" >&2
  exit 1
fi

if ! command -v timeout >/dev/null 2>&1; then
  timeout() { _t=$1; shift; "$@"; }
fi

PASS=0
FAIL=0
failed=""

run_prog() { # name source flags expect_grep
  name=$1; src=$2; flags=$3; expect=$4
  exe="$OUT/$name"
  log="$OUT/$name.build.log"
  if ! timeout 120 "$CPLUS" $flags "$src" -I"$ROOT" -o "$exe" >"$log" 2>&1; then
    FAIL=$((FAIL + 1)); failed="$failed\n  - $name (build); see $log"
    echo "  FAIL build $name"
    tail -6 "$log" 2>/dev/null | sed 's/^/       /'
    return
  fi
  if ! timeout 300 "$exe" >"$OUT/$name.out" 2>"$OUT/$name.err"; then
    FAIL=$((FAIL + 1)); failed="$failed\n  - $name (run); see $OUT/$name.out"
    echo "  FAIL run $name"
    tail -6 "$OUT/$name.out" 2>/dev/null | sed 's/^/       /'
    return
  fi
  if [ -n "$expect" ] && ! grep -qF "$expect" "$OUT/$name.out"; then
    FAIL=$((FAIL + 1)); failed="$failed\n  - $name (summary '$expect'); see $OUT/$name.out"
    echo "  FAIL summary $name: expected '$expect'"
    return
  fi
  PASS=$((PASS + 1))
  echo "  ok   $name"
}

run_prog internal_alloc_policy_test stdlib/internal_alloc_policy_test.cp \
  "--legacy-c --sanitize=none" "INTERNAL_ALLOC_POLICY"
run_prog internal_memory_test stdlib/internal_memory_test.cp \
  "--legacy-c --sanitize=none" "INTERNAL_MEMORY"
run_prog internal_deep_memory_bounds_test stdlib/internal_deep_memory_bounds_test.cp \
  "--default --no-werror --sanitize=none" "MEMORY_BOUNDS"
run_prog internal_softbound_test stdlib/internal_softbound_test.cp \
  "--legacy-c --sanitize=none" "SOFTBOUND"
run_prog internal_memory_ownership_test stdlib/internal_memory_ownership_test.cp \
  "--legacy-c --sanitize=none" "MEMORY_OWNERSHIP"
run_prog internal_f100_mem_guarded_test stdlib/internal_f100_mem_guarded_test.cp \
  "--legacy-c --sanitize=none" "f100_mem_guarded: 1200 cases ok"
run_prog internal_f100_mem_tokens_test stdlib/internal_f100_mem_tokens_test.cp \
  "--legacy-c --sanitize=none" "f100_mem_tokens: 1200 cases ok"
run_prog internal_lifetime_hardening_test stdlib/internal_lifetime_hardening_test.cp \
  "--legacy-c --sanitize=none" "LIFETIME_HARDEN"
run_prog internal_bounds_redteam_test stdlib/internal_bounds_redteam_test.cp \
  "--legacy-c --sanitize=none" "REDTEAM bounds"

# The predicate counts must show zero failures for every summary line that
# prints "<checks> <failures>".
for out in "$OUT"/*.out; do
  [ -f "$out" ] || continue
  if grep -qE '^(INTERNAL_ALLOC_POLICY|INTERNAL_MEMORY|MEMORY_BOUNDS|SOFTBOUND|MEMORY_OWNERSHIP|LIFETIME_HARDEN) [0-9]+ [1-9][0-9]*$' "$out"; then
    FAIL=$((FAIL + 1))
    failed="$failed\n  - nonzero failure count in $out"
    echo "  FAIL $out reports nonzero failures"
  fi
  if grep -qE '^REDTEAM bounds [0-9]+ [0-9]+ [1-9][0-9]*|[0-9]+ [1-9][0-9]* [0-9]+$' "$out"; then
    FAIL=$((FAIL + 1))
    failed="$failed\n  - redteam failures in $out"
    echo "  FAIL $out reports redteam crashes/corruptions"
  fi
done

echo "internal visibility tests: $PASS passed, $FAIL failed"
if [ "$FAIL" -ne 0 ]; then
  printf '%b\n' "$failed"
  exit 1
fi
exit 0
