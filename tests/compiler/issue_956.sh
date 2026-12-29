#!/bin/sh
# Regression test for defect #956.
#
# Access through a VLA typedef alias past its extent (`typedef int Vec[n];
# Vec v; v[9] = 1;`) must be rejected like the plain VLA form, while in-bounds
# access through the alias still compiles and runs in Safe and STRICT.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-956.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_956: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"
cat > alias_ok.c <<'EOF2'
#include <stdio.h>
int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  v[0] = 1;
  v[3] = 7;
  printf("%zu %d %d\n", sizeof(Vec), v[0], v[3]);
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" build alias_ok.c -std=c11 --sanitize=none \
    -w -o ok_safe >log_ok_safe 2>&1; then
  fail "Safe mode rejected in-bounds VLA typedef access" log_ok_safe
fi
out=$(./ok_safe)
[ "$out" = "16 1 7" ] || fail "Safe mode printed '$out'"
if ! run_timeout 60 "$CPLUS" --strict build alias_ok.c -std=c11 \
    --sanitize=none -w -o ok_strict >log_ok_strict 2>&1; then
  fail "STRICT rejected in-bounds VLA typedef access" log_ok_strict
fi
out=$(./ok_strict)
[ "$out" = "16 1 7" ] || fail "STRICT printed '$out'"

cat > alias_oob.c <<'EOF2'
int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  v[0] = 1;
  v[9] = 1;
  return v[0];
}
EOF2
if run_timeout 60 "$CPLUS" build alias_oob.c -std=c11 --sanitize=none \
    -w -o oob_safe >log_oob_safe 2>&1; then
  fail "Safe mode accepted out-of-bounds VLA typedef access" log_oob_safe
fi
grep -q 'CPLUS-BOUNDS' log_oob_safe ||
  fail "Safe mode missing [CPLUS-BOUNDS] diagnostic" log_oob_safe
if run_timeout 60 "$CPLUS" --strict build alias_oob.c -std=c11 \
    --sanitize=none -w -o oob_strict >log_oob_strict 2>&1; then
  fail "STRICT accepted out-of-bounds VLA typedef access" log_oob_strict
fi
grep -q 'CPLUS-BOUNDS' log_oob_strict ||
  fail "STRICT missing [CPLUS-BOUNDS] diagnostic" log_oob_strict

cat > plain_oob.c <<'EOF2'
int main(void) {
  int n = 4;
  int a[n];
  a[0] = 1;
  a[9] = 1;
  return a[0];
}
EOF2
if run_timeout 60 "$CPLUS" build plain_oob.c -std=c11 --sanitize=none \
    -w -o plain >log_plain 2>&1; then
  fail "plain VLA out-of-bounds access was accepted" log_plain
fi
grep -q 'CPLUS-BOUNDS' log_plain ||
  fail "plain VLA missing [CPLUS-BOUNDS] diagnostic" log_plain

echo "issue_956: PASS"
exit 0
