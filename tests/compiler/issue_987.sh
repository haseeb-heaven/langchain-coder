#!/bin/sh
# Regression test for defect #987.
#
# A dynamic subscript into a fixed-size array member (`p->arr[i]`,
# `a.arr[i]`, `this->arr[i]`) must receive the same C+ runtime bounds check as
# a local array: OOB reads and writes trap even with --sanitize=none, while
# in-range dynamic member subscripts keep working.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-987.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_987: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"

# Run an OOB binary and require a C+ bounds error instead of silent corruption.
expect_oob() {
  bin=$1
  rm -f run.exit
  { "./$bin" >"$bin.stdout" 2>"$bin.stderr"; echo $? >run.exit; } 2>/dev/null
  rc=$(cat run.exit)
  [ "$rc" -ne 0 ] || fail "$bin exited 0 instead of trapping"
  grep -q "index 4 is outside the bounds of 'arr' (length 4)" \
    "$bin.stderr" || fail "$bin missing C+ bounds diagnostic" "$bin.stderr"
}

cat > member_ok.c <<'EOF2'
#include <stdio.h>
struct A { int arr[4]; };
int main(void) {
  struct A a = {{1, 2, 3, 4}};
  struct A *p = &a;
  int i = 2;
  printf("%d %d\n", a.arr[i], p->arr[i + 1]);
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" --no-werror member_ok.c -O0 \
    --sanitize=none -o ok_safe >log_ok_safe 2>&1; then
  fail "Safe mode rejected in-range dynamic member subscript" log_ok_safe
fi
out=$(./ok_safe)
[ "$out" = "3 4" ] || fail "in-range member subscript printed '$out'"

cat > member_method_ok.cp <<'EOF2'
#include <stdio.h>
class Box {
public:
  int arr[4];
  int get(int i) { return this->arr[i]; }
};
int main(void) {
  Box b;
  b.arr[0] = 1; b.arr[1] = 2; b.arr[2] = 3; b.arr[3] = 4;
  int i = 1;
  printf("%d\n", b.get(i));
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" --no-werror member_method_ok.cp -O0 \
    --sanitize=none -o method_ok >log_method_ok 2>&1; then
  fail "in-range this->arr[i] rejected" log_method_ok
fi
out=$(./method_ok)
[ "$out" = "2" ] || fail "this->arr[i] printed '$out'"

cat > member_read_oob.c <<'EOF2'
#include <stdio.h>
struct A { int arr[4]; };
int get(struct A *p, int i) { return p->arr[i]; }
int main(int argc, char **argv) {
  struct A a = {{1, 2, 3, 4}};
  int idx = argc + 3;
  printf("before\n");
  fflush(stdout);
  printf("%d\n", get(&a, idx));
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" --no-werror member_read_oob.c -O0 \
    -o read_san >log_read_san 2>&1; then
  fail "OOB read failed to compile (default sanitizers)" log_read_san
fi
expect_oob read_san log_read_san
if ! run_timeout 60 "$CPLUS" --no-werror member_read_oob.c -O0 \
    --sanitize=none -o read_none >log_read_none 2>&1; then
  fail "OOB read failed to compile (--sanitize=none)" log_read_none
fi
expect_oob read_none log_read_none

cat > member_write_oob.c <<'EOF2'
#include <stdio.h>
struct A { int arr[4]; int guard; };
int set(struct A *p, int i) { p->arr[i] = 99; return p->guard; }
int main(int argc, char **argv) {
  struct A a = {{1, 2, 3, 4}, 7};
  int idx = argc + 3;
  int r = set(&a, idx);
  printf("guard=%d return=%d\n", a.guard, r);
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" --no-werror member_write_oob.c -O0 \
    --sanitize=none -o write_none >log_write_none 2>&1; then
  fail "OOB write failed to compile (--sanitize=none)" log_write_none
fi
expect_oob write_none log_write_none

cat > member_const_oob.c <<'EOF2'
struct A { int arr[4]; };
int get(struct A *p) { return p->arr[10]; }
int main(void) {
  struct A a = {{1, 2, 3, 4}};
  return get(&a);
}
EOF2
if run_timeout 60 "$CPLUS" check member_const_oob.c --sanitize=none \
    >log_const_oob 2>&1; then
  fail "constant OOB member subscript was accepted" log_const_oob
fi
grep -q 'CPLUS-SAFE-BOUNDS' log_const_oob ||
  fail "constant OOB member subscript missing [CPLUS-SAFE-BOUNDS]" log_const_oob

echo "issue_987: PASS"
exit 0
