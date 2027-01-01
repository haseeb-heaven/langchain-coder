#!/bin/sh
# Regression test for defect #1020.
#
# Dynamic subscripts into 3D arrays, pointer-to-row (`int (*r)[N]`),
# typedef-row arrays and interior element pointers must receive the same C+
# runtime bounds check as the 2D control, so an out-of-bounds access traps
# even with --sanitize=none.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-1020.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_1020: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"

# Build a program with runtime bounds checks only (no sanitizer), then run it
# with an argument so `argc` is 1 and the dynamic index goes out of bounds.
expect_oob() {
  name=$1
  wantmsg=$2
  if ! run_timeout 90 "$CPLUS" --no-werror --emit-c "$name.emit.c" \
      --sanitize=none "$name.cp" -o "$name.bin" >"$name.build.log" 2>&1; then
    fail "$name: --sanitize=none build failed" "$name.build.log"
  fi
  grep -q "__cplus_bounds_check" "$name.emit.c" \
    || fail "$name: emitted C has no __cplus_bounds_check" "$name.emit.c"
  if [ -z "$wantmsg" ]; then
    rm -f "$name.exit"
    { "./$name.bin" x >"$name.stdout" 2>"$name.stderr"; echo $? >"$name.exit"; } \
      2>/dev/null
    rc=$(cat "$name.exit")
    [ "$rc" -ne 0 ] || fail "$name: OOB access exited 0" "$name.stderr"
    grep -q "C+ error: index .* is outside the bounds of" "$name.stderr" \
      || fail "$name: missing C+ bounds diagnostic" "$name.stderr"
    grep -q "$wantmsg" "$name.stderr" \
      || fail "$name: diagnostic does not name '$wantmsg'" "$name.stderr"
  fi
}

cat > control2d.cp <<'EOF'
int main(int argc, char **argv) {
  (void)argv;
  int m[2][3] = {{0}};
  int j = argc + 30;
  m[0][j] = 1;
  return 0;
}
EOF
expect_oob control2d "'m[]' (length 3)"

cat > cube3d.cp <<'EOF'
int main(int argc, char **argv) {
  (void)argv;
  int m[2][3][4] = {{{0}}};
  int j = argc + 30;
  m[0][0][j] = 1;
  return 0;
}
EOF
expect_oob cube3d "'m[][]' (length 4)"

cat > rowptr_col.cp <<'EOF'
int main(int argc, char **argv) {
  (void)argv;
  int m[2][3] = {{0}};
  int (*r)[3] = m;
  int j = argc + 30;
  r[1][j] = 1;
  return 0;
}
EOF
expect_oob rowptr_col "'r[]' (length 3)"

cat > rowptr_row.cp <<'EOF'
int main(int argc, char **argv) {
  (void)argv;
  int m[2][3] = {{0}};
  int (*r)[3] = m;
  r[argc + 1][0] = 1;
  return 0;
}
EOF
expect_oob rowptr_row "'r' (length 2)"

cat > typedefrow.cp <<'EOF'
typedef int Row[3];
int main(int argc, char **argv) {
  (void)argv;
  Row m[2] = {{0}};
  int j = argc + 30;
  m[0][j] = 1;
  return 0;
}
EOF
expect_oob typedefrow "'m[]' (length 3)"

cat > flatptr.cp <<'EOF'
int main(int argc, char **argv) {
  (void)argv;
  int m[2][3] = {{0}};
  int *p = &m[0][0];
  int j = argc + 30;
  p[j] = 1;
  return 0;
}
EOF
expect_oob flatptr "'m[]' (length 6)"

cat > inrange.cp <<'EOF'
#include <stdio.h>
typedef int Row[3];
int main(int argc, char **argv) {
  (void)argv;
  int m[2][3][4] = {{{0}}};
  int j = argc - 1;
  m[0][0][j] = 7;
  int r2[2][3] = {{0}};
  int (*r)[3] = r2;
  r[1][j] = 8;
  Row t[2] = {{0}};
  t[0][j] = 9;
  int *p = &r2[0][0];
  p[j] = 10;
  printf("%d %d %d %d\n", m[0][0][j], r[1][j], t[0][j], p[j]);
  return 0;
}
EOF
for flag in "" "--strict"; do
  if ! run_timeout 90 "$CPLUS" $flag --no-werror --sanitize=none inrange.cp \
      -o inrange.bin >inrange.log 2>&1; then
    fail "in-range program rejected (${flag:-safe})" inrange.log
  fi
  out=$(./inrange.bin)
  [ "$out" = "7 8 9 10" ] || fail "in-range program printed '$out'" inrange.log
done

echo "issue_1020: PASS"
