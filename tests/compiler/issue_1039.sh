#!/bin/sh
# Regression test for #1039: an oversized fixed-capacity template argument is
# rejected with a diagnostic instead of aborting the compiler with an uncaught
# std::out_of_range (std::stoi) or std::invalid_argument/std::out_of_range
# (std::stoull).
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue1039.XXXXXX")
trap 'rm -rf "$T"' EXIT
cd "$T" || exit 1

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_1039: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -12 "$@" 2>/dev/null
  exit 1
}

# expect_range_diag <name> <source>
expect_range_diag() {
  name=$1
  src=$2
  printf '%s\n' "$src" > "$name.cp"
  run_timeout 120 "$CPLUS" --no-werror "$name.cp" -o "$name" >"$name.log" 2>&1
  rc=$?
  [ "$rc" -ne 0 ] || fail "$name: oversized capacity was accepted"
  # 128+n is a fatal signal; 134 is SIGABRT from an uncaught exception.
  [ "$rc" -lt 128 ] || fail "$name: compiler died from signal (exit $rc)" "$name.log"
  grep -qi "out of range" "$name.log" ||
    fail "$name: missing range diagnostic" "$name.log"
  if grep -qiE "libc\+\+abi|terminating|Abort trap|uncaught" "$name.log"; then
    fail "$name: compiler aborted instead of diagnosing" "$name.log"
  fi
}

# Past INT_MAX: the std::stoi site in renderFixedSequence.
expect_range_diag stoi_array 'int main(void) { array<int, 99999999999> a = {1}; return 0; }'
expect_range_diag stoi_edge 'int main(void) { array<int, 2147483648> a = {1}; return 0; }'
expect_range_diag stoi_inplace 'int main(void) { inplace_vector<int, 99999999999> a = {1}; return 0; }'

# Past ULLONG_MAX: the std::stoull site in the initializer lowering.
expect_range_diag stoull_array 'int main(void) { array<int, 99999999999999999999999999> a = {1, 2}; return 0; }'
expect_range_diag stoull_inplace 'int main(void) { inplace_vector<int, 99999999999999999999999999> a = {1, 2}; return 0; }'

# The same capacity without an initializer reaches the same diagnostic.
expect_range_diag stoi_bare 'int main(void) { array<int, 99999999999> a; return 0; }'

# Control: a small fixed capacity still compiles, runs and keeps its value.
cat > ok.cp <<'EOF'
#include <stdio.h>
int main(void) {
  array<int, 4> a = {1, 2, 3, 4};
  printf("%d\n", a.get(2));
  return 0;
}
EOF
if ! run_timeout 120 "$CPLUS" --no-werror ok.cp -o ok >ok.log 2>&1; then
  fail "valid array<int, 4> was rejected" ok.log
fi
out=$(./ok)
[ "$out" = "3" ] || fail "valid array<int, 4> printed '$out'"

echo "issue_1039: PASS"
exit 0
