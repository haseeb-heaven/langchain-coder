#!/bin/sh
# Regression test for defect #1041.
#
# `for (auto *p : arr)` over a pointer-element array must deduce `p` as the
# element type (`int *`), not pointer-to-pointer (`int **`).
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-1041.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_1041: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"

cat > range_auto_ptr.cp <<'EOF2'
#include <stdio.h>
int main(void) {
    int a = 1, b = 2;
    int *arr[2];
    arr[0] = &a; arr[1] = &b;
    for (auto *p : arr) { printf("%d\n", *p); }
    return 0;
}
EOF2

cat > range_auto_ptr_pp.cp <<'EOF2'
#include <stdio.h>
int main(void) {
    int a = 4, b = 5;
    int *pa = &a, *pb = &b;
    int **arr[2];
    arr[0] = &pa; arr[1] = &pb;
    int sum = 0;
    for (auto **q : arr) { sum += **q; }
    printf("%d\n", sum);
    return 0;
}
EOF2

check() {
  src=$1
  bin=$2
  want=$3
  mode=$4
  if [ "$mode" = strict ]; then
    if ! run_timeout 60 "$CPLUS" --strict --no-werror "$src" -O0 \
        --sanitize=none -o "$bin" >"$bin.log" 2>&1; then
      fail "$src (strict) failed to compile" "$bin.log"
    fi
  else
    if ! run_timeout 60 "$CPLUS" --no-werror "$src" -O0 \
        --sanitize=none -o "$bin" >"$bin.log" 2>&1; then
      fail "$src (default) failed to compile" "$bin.log"
    fi
  fi
  out=$(./"$bin" | tr '\n' ' ')
  [ "$out" = "$want" ] || fail "$src ($mode) printed '$out', want '$want'"
}

for mode in default strict; do
  check range_auto_ptr.cp "ap_$mode" "1 2 " "$mode"
  check range_auto_ptr_pp.cp "app_$mode" "9 " "$mode"
done

echo "issue_1041: PASS"
exit 0
