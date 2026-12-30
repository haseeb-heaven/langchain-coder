#!/bin/sh
# Regression test for defect #989.
#
# Pointer decay of a fixed-size array member (`int *p = s->arr; p[i]`) must
# keep the runtime bounds guard: OOB reads and writes trap even with
# --sanitize=none, while in-range dynamic subscripts keep working.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-989.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_989: FAIL ($1)"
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

cat > decay_ok.c <<'EOF2'
#include <stdio.h>
struct A { int arr[4]; };
int get(struct A *s, int i) { int *p = s->arr; return p[i]; }
int main(void) {
  struct A a = {{1, 2, 3, 4}};
  int i = 2;
  printf("%d\n", get(&a, i + 1));
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" --no-werror decay_ok.c -O0 \
    --sanitize=none -o ok_safe >log_ok_safe 2>&1; then
  fail "Safe mode rejected in-range decayed member subscript" log_ok_safe
fi
out=$(./ok_safe)
[ "$out" = "4" ] || fail "in-range decayed member subscript printed '$out'"

cat > decay_local_ok.c <<'EOF2'
#include <stdio.h>
struct A { int arr[4]; };
int main(void) {
  struct A a = {{1, 2, 3, 4}};
  int *p = a.arr;
  int i = 1;
  printf("%d\n", p[i]);
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" --no-werror decay_local_ok.c -O0 \
    --sanitize=none -o local_ok >log_local_ok 2>&1; then
  fail "in-range dot-member decay rejected" log_local_ok
fi
out=$(./local_ok)
[ "$out" = "2" ] || fail "dot-member decay printed '$out'"

cat > decay_method_ok.cp <<'EOF2'
#include <stdio.h>
class Box {
public:
  int arr[4];
  int via(int i) { int *p = this->arr; return p[i]; }
};
int main(void) {
  Box b;
  b.arr[0] = 1; b.arr[1] = 2; b.arr[2] = 3; b.arr[3] = 4;
  int i = 3;
  printf("%d\n", b.via(i));
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" --no-werror decay_method_ok.cp -O0 \
    --sanitize=none -o method_ok >log_method_ok 2>&1; then
  fail "in-range this->arr decay rejected" log_method_ok
fi
out=$(./method_ok)
[ "$out" = "4" ] || fail "this->arr decay printed '$out'"

cat > decay_read_oob.c <<'EOF2'
#include <stdio.h>
struct A { int arr[4]; int guard; };
int get(struct A *s, int i) { int *p = s->arr; return p[i]; }
int main(int argc, char **argv) {
  struct A a = {{1, 2, 3, 4}, 7};
  int idx = argc + 3;
  printf("before\n");
  fflush(stdout);
  printf("%d\n", get(&a, idx));
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" --no-werror decay_read_oob.c -O0 \
    -o read_san >log_read_san 2>&1; then
  fail "OOB decay read failed to compile (default sanitizers)" log_read_san
fi
expect_oob read_san log_read_san
if ! run_timeout 60 "$CPLUS" --no-werror decay_read_oob.c -O0 \
    --sanitize=none -o read_none >log_read_none 2>&1; then
  fail "OOB decay read failed to compile (--sanitize=none)" log_read_none
fi
expect_oob read_none log_read_none

cat > decay_write_oob.c <<'EOF2'
#include <stdio.h>
struct A { int arr[4]; int guard; };
int set(struct A *s, int i) { int *p = s->arr; p[i] = 99; return s->guard; }
int main(int argc, char **argv) {
  struct A a = {{1, 2, 3, 4}, 7};
  int idx = argc + 3;
  int r = set(&a, idx);
  printf("guard=%d return=%d\n", a.guard, r);
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" --no-werror decay_write_oob.c -O0 \
    --sanitize=none -o write_none >log_write_none 2>&1; then
  fail "OOB decay write failed to compile (--sanitize=none)" log_write_none
fi
expect_oob write_none log_write_none

cat > decay_dot_oob.c <<'EOF2'
#include <stdio.h>
struct A { int arr[4]; int guard; };
int main(int argc, char **argv) {
  struct A a = {{1, 2, 3, 4}, 7};
  int *p = a.arr;
  int idx = argc + 3;
  printf("guard=%d\n", p[idx]);
  return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" --no-werror decay_dot_oob.c -O0 \
    --sanitize=none -o dot_none >log_dot_none 2>&1; then
  fail "OOB dot decay failed to compile (--sanitize=none)" log_dot_none
fi
expect_oob dot_none log_dot_none

echo "issue_989: PASS"
exit 0
