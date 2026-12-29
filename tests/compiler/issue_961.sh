#!/bin/sh
# Regression test for defect #961.
#
# Dynamic subscripts through VLA typedef objects and aliases (`Vec *`,
# `Vec[N]`) must be bounds-guarded in Safe and STRICT, while constant
# out-of-bounds subscripts through the same aliases are rejected statically.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-961.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_961: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"
cat > ok.c <<'EOF2'
#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  for (int k = 0; k < n; k++) v[k] = k;
  int i = argc + 1;
  printf("%d %d\n", v[i], v[0]);
  Vec arr[2];
  for (int r = 0; r < 2; r++)
    for (int k = 0; k < n; k++) arr[r][k] = r * 10 + k;
  int j = argc - 1;
  printf("%d %d\n", arr[j][3], arr[0][i]);
  Vec *pv = &v;
  int p = argc - 1;
  printf("%d %d\n", pv[p][2], (*pv)[1]);
  return 0;
}
EOF2
for mode in safe strict; do
  if [ "$mode" = strict ]; then strictflag=--strict; else strictflag=; fi
  if ! run_timeout 60 "$CPLUS" $strictflag build ok.c -std=c11 \
      --sanitize=none -w -o ok_$mode >log_ok_$mode 2>&1; then
    fail "$mode rejected in-bounds VLA typedef alias access" log_ok_$mode
  fi
  out=$(./ok_$mode)
  want='2 0
3 2
2 1'
  [ "$out" = "$want" ] || fail "$mode printed '$out'" log_ok_$mode
done

cat > oob_v.c <<'EOF2'
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  for (int k = 0; k < n; k++) v[k] = k;
  int i = argc + 3;
  v[i] = 99;
  return 0;
}
EOF2
cat > oob_arr.c <<'EOF2'
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec arr[2];
  arr[0][0] = 0;
  int i = argc + 3;
  arr[0][i] = 1;
  return 0;
}
EOF2
cat > oob_pv.c <<'EOF2'
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  Vec *pv = &v;
  int i = argc + 3;
  pv[0][i] = 2;
  return 0;
}
EOF2
for src in oob_v oob_arr oob_pv; do
  case $src in
    oob_v) diag="outside the bounds of 'v' (length 4)" ;;
    oob_arr) diag="outside the bounds of 'arr' (length 4)" ;;
    oob_pv) diag="outside the bounds of 'pv' (length 4)" ;;
  esac
  for mode in safe strict; do
    if [ "$mode" = strict ]; then strictflag=--strict; else strictflag=; fi
    if ! run_timeout 60 "$CPLUS" $strictflag build $src.c -std=c11 \
        --sanitize=none -w -o ${src}_$mode >log_${src}_$mode 2>&1; then
      fail "$mode rejected the dynamic VLA typedef program ($src)" log_${src}_$mode
    fi
    run_timeout 10 ./${src}_$mode >run_${src}_$mode 2>&1
    rc=$?
    if [ "$rc" -eq 0 ]; then
      fail "$mode ran out-of-bounds VLA typedef access unchecked ($src)"
    fi
    [ "$rc" -eq 134 ] || fail "$src ($mode) exited $rc, expected 134" run_${src}_$mode
    grep -qF "$diag" run_${src}_$mode ||
      fail "$src ($mode) missing '$diag'" run_${src}_$mode
  done
done

cat > const_oob.c <<'EOF2'
int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  Vec arr[2];
  arr[0][4] = 1;
  Vec *pv = &v;
  pv[0][4] = 2;
  return 0;
}
EOF2
for mode in safe strict; do
  if [ "$mode" = strict ]; then strictflag=--strict; else strictflag=; fi
  if run_timeout 60 "$CPLUS" $strictflag build const_oob.c -std=c11 \
      --sanitize=none -w -o const_$mode >log_const_$mode 2>&1; then
    fail "$mode accepted a constant out-of-bounds VLA typedef alias" log_const_$mode
  fi
  grep -q 'CPLUS-BOUNDS' log_const_$mode ||
    fail "$mode missing [CPLUS-BOUNDS] diagnostic" log_const_$mode
done

echo "issue_961: PASS"
exit 0
