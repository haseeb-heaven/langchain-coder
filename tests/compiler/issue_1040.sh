#!/bin/sh
# Regression test for defect #1040.
#
# `using Name = Type;` with a function-pointer or array type must lower to a
# typedef whose declarator is syntactically valid, not `typedef int (*)(int)
# Name;` / `typedef char[8] Name;`.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-1040.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_1040: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"

cat > alias_fnptr.cp <<'EOF2'
#include <stdio.h>
using Callback = int (*)(int);
using Buf = char[8];
using IntPtr = int *;
using Row = int (*)[3];
static int twice(int x) { return x * 2; }
int main(void) {
    Callback cb = twice;
    Buf b;
    for (int i = 0; i < 8; i++)
        b[i] = (char)(i + 1);
    int v = 3;
    IntPtr p = &v;
    int row[3] = {10, 20, 30};
    Row rp = &row;
    printf("%d %zu %d %d %d\n", cb(21), sizeof(Buf), (int)b[7], *p, (*rp)[1]);
    return 0;
}
EOF2

cat > alias_syntax.cp <<'EOF2'
using Callback = int (*)(int);
using Buf = char[8];
int main(void) { return 0; }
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
  out=$(./"$bin")
  [ "$out" = "$want" ] || fail "$src ($mode) printed '$out', want '$want'"
}

for mode in default strict; do
  check alias_syntax.cp "syntax_$mode" "" "$mode"
  check alias_fnptr.cp "fnptr_$mode" "42 8 8 3 20" "$mode"
done

echo "issue_1040: PASS"
exit 0
