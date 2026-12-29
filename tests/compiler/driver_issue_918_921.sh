#!/bin/sh
# Regression tests for driver defects #918, #919, #920 and #921.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-driver.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "driver_issue_918_921: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

# --- #918: directory names must not shadow legacy subcommands --------------
mkdir -p "$T/918" && cd "$T/918" || fail "918 setup"
printf 'int main(void){return 0;}\n' > main.cp
mkdir build run check
if ! run_timeout 60 "$CPLUS" build main.cp -o app >log1 2>&1; then
  fail "918: build shadowed by build/ directory" log1
fi
[ -x app ] || fail "918: build did not create app"
mkdir dirbuild && mv main.cp dirbuild/ && cd dirbuild
if ! run_timeout 60 "$CPLUS" build main.cp -o app >../log2 2>&1; then
  fail "918: build dir in parent cwd" ../log2
fi
cd "$T/918"
printf 'int main(void){return 7;}\n' > prog.cp
if ! run_timeout 60 "$CPLUS" check prog.cp >log3 2>&1; then
  fail "918: check shadowed by check/ directory" log3
fi
printf 'int main(void){return 0;}\n' > runprog.cp
if ! run_timeout 60 "$CPLUS" run runprog.cp >log4 2>&1; then
  fail "918: run shadowed by run/ directory" log4
fi
# An existing regular source file named `help` must compile, not print usage.
printf 'int main(void){return 0;}\n' > help
if ! run_timeout 60 "$CPLUS" help >log5 2>&1; then
  fail "918: file named help failed to compile" log5
fi
[ -x a.out ] || {
  if ! run_timeout 60 "$CPLUS" --help >log5 2>&1; then
    fail "918: --help regression" log5
  fi
  fail "918: file named help was not compiled (usage was printed)"
}
# A regular source file named `build` still compiles as an input.
mkdir -p "$T/918_file" && cd "$T/918_file" || fail "918 file setup"
printf 'int main(void){return 0;}\n' > build
if ! run_timeout 60 "$CPLUS" build >log6 2>&1; then
  fail "918: regular file named build failed to compile" log6
fi
[ -x a.out ] || fail "918: regular file named build did not produce a.out"
mkdir -p "$T/918_help"
cd "$T/918_help" || fail "918 help setup"
if ! run_timeout 60 "$CPLUS" help >log7 2>&1; then
  fail "918: bare help should print usage and exit 0" log7
fi
grep -q "usage:" log7 || fail "918: bare help did not print usage"

# --- #919: compile-affecting two-token flags reach the backend ------------
mkdir -p "$T/919/inc" && cd "$T/919" || fail "919 setup"
printf 'int helper_from_include(void){return 42;}\n' > inc/h1.h
printf '#define MAGIC 7\n' > inc/m1.h
printf '#include "h1.h"\nint main(void){return helper_from_include()==42?0:1;}\n' > isys.c
printf 'int main(void){return helper_from_include()==42?0:1;}\n' > inc.c
printf 'int main(void){return MAGIC==7?0:1;}\n' > mac.c
if ! run_timeout 60 "$CPLUS" isys.c -isystem inc -o app_sys >log1 2>&1; then
  fail "919: -isystem DIR dropped" log1
fi
./app_sys || fail "919: app_sys runtime"
if ! run_timeout 60 "$CPLUS" inc.c -Iinc -include h1.h -o app_inc >log2 2>&1; then
  fail "919: -include FILE dropped" log2
fi
./app_inc || fail "919: app_inc runtime"
if ! run_timeout 60 "$CPLUS" mac.c -Iinc -imacros m1.h -o app_mac >log3 2>&1; then
  fail "919: -imacros FILE dropped" log3
fi
./app_mac || fail "919: app_mac runtime"
if ! run_timeout 60 "$CPLUS" --legacy-c inc.c -Iinc -include h1.h -o app_leg >log4 2>&1; then
  fail "919: --legacy-c -include dropped" log4
fi
./app_leg || fail "919: app_leg runtime"

# --- #920: -c -S names the assembly artifact <stem>.s ---------------------
mkdir -p "$T/920" && cd "$T/920" || fail "920 setup"
printf 'int main(void){return 0;}\n' > main.cp
if ! run_timeout 60 "$CPLUS" -c -S main.cp >log1 2>&1; then
  fail "920: -c -S failed" log1
fi
[ -s main.s ] || fail "920: -c -S did not create main.s"
[ ! -e main.o ] || fail "920: -c -S created main.o"
grep -q "main" main.s || fail "920: main.s lacks assembly for main"
[ ! -e main.s.cplus-summary ] || fail "920: -c -S wrote an object sidecar"
rm -f main.s
if ! run_timeout 60 "$CPLUS" -S -c main.cp >log2 2>&1; then
  fail "920: -S -c failed" log2
fi
[ -s main.s ] || fail "920: -S -c did not create main.s"
[ ! -e main.o ] || fail "920: -S -c created main.o"

# --- #921: -c -o /dev/null skips the sidecars instead of failing -----------
mkdir -p "$T/921" && cd "$T/921" || fail "921 setup"
printf 'int main(void){return 0;}\n' > main.cp
if ! run_timeout 60 "$CPLUS" -c main.cp -o /dev/null >log1 2>&1; then
  fail "921: -c -o /dev/null failed" log1
fi
if ! run_timeout 60 "$CPLUS" -c main.cp -o /dev/stdout >obj_via_stdout 2>log2; then
  fail "921: -c -o /dev/stdout failed" log2
fi
[ -s obj_via_stdout ] || fail "921: -o /dev/stdout produced no object"
if ! run_timeout 60 "$CPLUS" -c main.cp -o out.o >log3 2>&1; then
  fail "921: -c -o out.o failed" log3
fi
[ -f out.o ] || fail "921: -o out.o missing"
[ -f out.o.cplus-summary ] || fail "921: normal -c lost its summary sidecar"

echo "driver_issue_918_921: PASS"
exit 0
