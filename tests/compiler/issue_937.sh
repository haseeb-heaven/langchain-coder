#!/bin/sh
# Regression test for defect #937.
#
# A function-scope C11 VLA typedef must not be lowered as an initialized
# pointer variable (`typedef int *Vec = cplus_alloc_array(...)`).
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-937.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_937: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"
cat > vla_typedef.c <<'EOF2'
#include <stdio.h>
int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  v[2] = 7;
  printf("%zu %d\n", sizeof(Vec), v[2]);
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" build vla_typedef.c -std=c11 --sanitize=none \
    -w -o vt_safe >log_safe 2>&1; then
  fail "Safe mode rejected the VLA typedef" log_safe
fi
out=$(./vt_safe)
[ "$out" = "16 7" ] || fail "Safe mode printed '$out'"
if ! run_timeout 60 "$CPLUS" --strict build vla_typedef.c -std=c11 \
    --sanitize=none -w -o vt_strict >log_strict 2>&1; then
  fail "STRICT rejected the VLA typedef" log_strict
fi
out=$(./vt_strict)
[ "$out" = "16 7" ] || fail "STRICT printed '$out'"

echo "issue_937: PASS"
exit 0
