#!/bin/sh
# Regression test for defect #940.
#
# --legacy-c must accept ordinary C99/C11 constructs as clang and Safe mode do.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-940.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_940: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"
cat > restrict_legacy.c <<'EOF2'
#include <stdio.h>
static int add(int *restrict a, int n) {
  int s = 0;
  for (int i = 0; i < n; i++) s += a[i];
  return s;
}
int main(void) {
  int x[2] = { 1, 2 };
  printf("%d\n", add(x, 2));
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" --legacy-c build restrict_legacy.c \
    --sanitize=none -w -o rl_leg >log_restrict 2>&1; then
  fail "--legacy-c rejected restrict" log_restrict
fi
out=$(./rl_leg)
[ "$out" = "3" ] || fail "restrict program printed '$out'"

cat > c99_scope.c <<'EOF2'
#include <stdio.h>
int main(void) {
  int s = 0;
  for (int i = 0; i < 3; i++) s += i;
  for (int i = 0; i < 4; i++) s += i;
  printf("%d %d\n", s, (int)(_Alignof(int) == sizeof(int)));
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" --legacy-c build c99_scope.c --sanitize=none \
    -w -o scope_leg >log_scope 2>&1; then
  fail "--legacy-c rejected C99 for-init/_Alignof" log_scope
fi
out=$(./scope_leg)
[ "$out" = "9 1" ] || fail "C99 scope program printed '$out'"

# Explicit user -std= must still win over the legacy default.
cat > c89_explicit.c <<'EOF2'
#include <stdio.h>
int main(void) { printf("ok\n"); return 0; }
EOF2
if ! run_timeout 60 "$CPLUS" --legacy-c build c89_explicit.c -std=c89 \
    --sanitize=none -w -o c89_leg >log_std 2>&1; then
  fail "explicit -std=c89 failed" log_std
fi
out=$(./c89_leg)
[ "$out" = "ok" ] || fail "explicit -std=c89 printed '$out'"

echo "issue_940: PASS"
exit 0
