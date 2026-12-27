#!/bin/sh
# Advanced C+ syntax gate: examples/cplus_syntax files 006-010.
# POSIX sh only. Prints: CPLUS_SYNTAX_ADV <cases> <pass> <fail>
# 006/007/008/010 are built and run; 009 is checked (never linked).
set -u

D=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
R=$(CDPATH= cd -- "$D/../.." && pwd)
S="$R/examples/cplus_syntax"

if [ -n "${CPLUS_BIN:-}" ]; then
  C=$CPLUS_BIN
elif [ -n "${CPLUS_BUILD_ROOT:-}" ]; then
  if [ -x "$CPLUS_BUILD_ROOT/build/c+" ]; then
    C=$CPLUS_BUILD_ROOT/build/c+
  else
    C=$CPLUS_BUILD_ROOT/build-alpha/c+
  fi
elif [ -x "$R/build/c+" ]; then
  # build/c+ is the documented layout (README, CI, SDK install).
  C=$R/build/c+
else
  C=$R/build-alpha/c+
fi
if [ ! -x "$C" ]; then
  echo "CPLUS_SYNTAX_ADV FAIL compiler not found: $C" >&2
  echo "CPLUS_SYNTAX_ADV 5 0 5"
  exit 1
fi
case "$C" in
  /*) ;;
  *) C=$(CDPATH= cd -- "$(dirname -- "$C")" && pwd)/$(basename -- "$C") ;;
esac

TMP=${TMPDIR:-/tmp}/cplus_syntax_adv_$$
mkdir -p "$TMP" || exit 2
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

# The gfx_nuklear facade resolves its plain-C backend header from the repo
# root, so no extra CPATH entry is required.

total=0
pass=0
fail=0
note() { echo "CPLUS_SYNTAX_ADV note $*" >&2; }

build_run() {
  name=$1
  want=$2
  total=$((total + 1))
  src="$S/$name.cp"
  bin="$TMP/$name.bin"
  out="$TMP/$name.out"
  exp="$TMP/$name.exp"
  log="$TMP/$name.log"
  if ! (cd "$R" && "$C" "$src" --default --sanitize=none -o "$bin") >"$log" 2>&1; then
    note "$name build failed"; tail -5 "$log" >&2; fail=$((fail + 1)); return
  fi
  "$bin" >"$out" 2>"$log"
  brc=$?
  if [ "$brc" -ne 0 ]; then
    note "$name run failed rc=$brc"; tail -5 "$log" >&2; fail=$((fail + 1)); return
  fi
  printf '%s\n' "$want" >"$exp"
  if cmp -s "$out" "$exp"; then
    pass=$((pass + 1))
  else
    note "$name golden mismatch"; diff "$exp" "$out" >&2 || :; fail=$((fail + 1))
  fi
}

build_run C+_006_TryCatch 'start
inner 42
middle
outer 1 boom
done'
build_run C+_007_GenericViews 'GEN 2 22 11 alpha 5 1 -1'
build_run C+_008_SafeFfi 'FFI frames=1 events=3 clicks=2 name=ok quit=0'
build_run C+_010_SafetyModes 'SAFE fail rc=-1 code=101 category=5 what=refused
SAFE ok rc=0 ok=1 text=alpha size=5'

total=$((total + 1))
src="$S/C+_009_CheckedArithmetic.cp"
dlog="$TMP/009.default.log"
slog="$TMP/009.strict.log"
(cd "$R" && "$C" -fsyntax-only --default "$src") >"$dlog" 2>&1
drc=$?
(cd "$R" && "$C" -fsyntax-only --strict "$src") >"$slog" 2>&1
src_rc=$?
ok=1
[ "$drc" -eq 1 ] || { note "009 default rc=$drc want 1"; ok=0; }
[ "$src_rc" -eq 1 ] || { note "009 strict rc=$src_rc want 1"; ok=0; }
grep -Fq "warning: [CPLUS-ARITH] signed integer overflow in call to 'add_checked'" "$dlog" || { note "009 default warning missing"; ok=0; }
grep -Fq "error: 1 C+ warning(s) treated as errors (default warning policy)" "$dlog" || { note "009 default warning policy missing"; ok=0; }
if grep -Fq "error: [CPLUS-ARITH]" "$dlog"; then note "009 default must not error on ARITH"; ok=0; fi
grep -Fq "error: [CPLUS-ARITH] signed integer overflow in call to 'add_checked'" "$slog" || { note "009 strict error missing"; ok=0; }
if [ "$ok" -eq 1 ]; then
  pass=$((pass + 1))
else
  tail -6 "$dlog" >&2
  tail -6 "$slog" >&2
  fail=$((fail + 1))
fi

echo "CPLUS_SYNTAX_ADV $total $pass $fail"
[ "$fail" -eq 0 ]
