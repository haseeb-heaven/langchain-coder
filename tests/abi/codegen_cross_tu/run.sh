#!/bin/sh
# Regression suite for ABI/code-generation defects fixed in the codegen audit:
#  - template instantiations must not define duplicate symbols across TUs
#  - function-pointer template type arguments must lower to valid C
#  - `auto fp = fn;` must decay a bare function designator to a pointer,
#    while a local variable shadowing a function keeps its own type
#
# Usage: CPLUS_BIN=/path/to/c+ sh tests/abi/codegen_cross_tu/run.sh
set -u
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
BIN=${CPLUS_BIN:-$ROOT/build/c+}
DIR=$(cd "$(dirname "$0")" && pwd)
CASES="$DIR/cases"
TMP=$(mktemp -d "${TMPDIR:-/tmp}/cplus-abi-codegen.XXXXXX") || exit 2
trap 'rm -rf "$TMP"' EXIT
pass=0
fail=0

check() {
  name=$1
  expected=$2
  shift 2
  for mode in --legacy-c --default --strict; do
    out="$TMP/$name.${mode#--}.bin"
    log="$TMP/$name.${mode#--}.log"
    if "$BIN" "$mode" --sanitize=none "$@" -o "$out" >"$log" 2>&1; then
      actual=$("$out" 2>>"$log")
      rc=$?
    else
      actual=""
      rc=99
    fi
    if [ "$rc" -eq 0 ] && [ "$actual" = "$expected" ]; then
      pass=$((pass + 1))
      echo "PASS $name $mode"
    else
      fail=$((fail + 1))
      echo "FAIL $name $mode (rc=$rc actual=[$actual])"
      sed -n '1,12p' "$log"
    fi
  done
}

check template_cross_tu "template_cross_tu 84 21" \
  "$CASES/template_cross_tu_a.cp" "$CASES/template_cross_tu_b.cp" \
  "$CASES/template_cross_tu_main.cp"
check template_fnptr_arg "fnptr_arg 4.50 6.00" \
  "$CASES/template_fnptr_arg.cp"
check auto_fn_designator "auto_fn 10 12 4" \
  "$CASES/auto_fn_designator.cp"
check auto_fn_shadow "auto_shadow 5 4 12" \
  "$CASES/auto_fn_shadow.cp"

echo "abi_codegen: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
