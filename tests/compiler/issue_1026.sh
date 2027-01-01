#!/bin/sh
# Regression test for defect #1026.
#
# Forming a one-past pointer into a struct member array (`&s.a[4]`,
# `&p->a[4]`, `&o.in.a[4]`) is legal C and must be accepted by `c+ check
# --strict` and by a Safe build, while an actual out-of-bounds access on the
# same member array stays rejected.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-1026.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_1026: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"

cat > onepast.c <<'EOF'
struct Inner { int a[4]; };
struct Outer { struct Inner in; int b[2]; };
int main(void) {
  struct Inner s = {0};
  struct Outer o = {{0}, {0}};
  struct Outer *po = &o;
  int *e1 = &s.a[4];
  int *e2 = &o.in.a[4];
  int *e3 = &po->in.a[4];
  int a[4] = {0};
  int *e4 = &a[4];
  if (e1 != s.a + 4) return 1;
  if (e2 != o.in.a + 4) return 2;
  if (e3 != po->in.a + 4) return 3;
  if (e4 != a + 4) return 4;
  return 0;
}
EOF

if ! run_timeout 60 "$CPLUS" check --strict onepast.c >check.log 2>&1; then
  fail "c+ check --strict rejected legal one-past pointer formation" check.log
fi
if ! run_timeout 60 "$CPLUS" --strict --no-werror --sanitize=none onepast.c \
    -o onepast >build.log 2>&1; then
  fail "strict Safe build rejected legal one-past pointer formation" build.log
fi
./onepast || fail "one-past program returned nonzero"

cat > oob_member.c <<'EOF'
struct S { int a[4]; };
int main(void) {
  struct S s = {0};
  int v = s.a[4];
  return v;
}
EOF
if run_timeout 60 "$CPLUS" check --strict oob_member.c >oob.log 2>&1; then
  fail "actual out-of-bounds member read was accepted" oob.log
fi
grep -q "CPLUS-BOUNDS" oob.log \
  || fail "out-of-bounds member read lacks a bounds diagnostic" oob.log

echo "issue_1026: PASS"
