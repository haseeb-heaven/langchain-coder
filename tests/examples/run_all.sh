#!/bin/sh
# End-to-end gate for every demo / app / game in examples/.
# Builds each suite with the current C+ compiler, executes it, and requires the
# suite's own proof marker to report zero failures.
#
#   CPLUS_BIN=$PWD/build/c+ sh tests/examples/run_all.sh
#
# Prints: EXAMPLES_ALL <suites> <pass> <fail> <skip>
# Every suite result is also written to $CPLUS_EXAMPLES_LOG/results.txt.
#
# The GUI app suites (Nuklear, microui, sokol, the games and media proofs)
# moved to the C+ Apps & Games Showcase repository; this gate covers the
# language examples that remain here.
set -u

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
cd "$ROOT" || exit 2
[ -x "$CPLUS" ] || { echo "EXAMPLES_ALL FAIL compiler not found: $CPLUS"; exit 1; }
case "$CPLUS" in /*) ;; *) CPLUS=$(CDPATH= cd -- "$(dirname -- "$CPLUS")" && pwd)/$(basename -- "$CPLUS") ;; esac
export CPLUS_BIN="$CPLUS" CPLUS="$CPLUS"

# SafeLibs and the DataStack runtime archives are optional build targets of
# the repository; build them when absent so a clean CI checkout works.
if [ ! -f "$ROOT/build/safe/libcplus_safecrt.a" ]; then
    sh "$ROOT/scripts/build_safecrt.sh" >/tmp/cplus_safecrt_build.log 2>&1 || {
        echo "EXAMPLES_ALL FAIL safecrt-build"; exit 1; }
fi
if [ ! -f "$ROOT/build/libc/libcplus_hardened.a" ]; then
    sh "$ROOT/tests/libc/build_libc.sh" >/tmp/cplus_libc_build.log 2>&1 || {
        echo "EXAMPLES_ALL FAIL libc-build"; exit 1; }
fi

LOG=${CPLUS_EXAMPLES_LOG:-"$ROOT/build/examples_all"}
mkdir -p "$LOG" || exit 2
RESULTS="$LOG/results.txt"
: >"$RESULTS"

. "$ROOT/examples/bounded.sh"

suites=0; pass=0; fail=0; skip=0
record() {
    echo "$1" | tee -a "$RESULTS"
}
run_suite() { # name extended-regex command...
    name=$1; pattern=$2; shift 2
    suites=$((suites + 1))
    if bounded 2400 "$@" >"$LOG/$name.log" 2>&1 && grep -Eq -- "$pattern" "$LOG/$name.log"; then
        pass=$((pass + 1))
        record "PASS  $name"
    else
        fail=$((fail + 1))
        record "FAIL  $name  (see $LOG/$name.log)"
        tail -5 "$LOG/$name.log" | sed 's/^/      /'
    fi
}

skip_suite() { # name reason
    suites=$((suites + 1))
    skip=$((skip + 1))
    record "SKIP  $1  ($2)"
}

have_pkg() { pkg-config --exists "$1" 2>/dev/null; }

# Every referenced source path must exist before anything builds.
run_suite sources "^EXAMPLES_SOURCES [0-9]+ [0-9]+ 0$" sh "$ROOT/tests/examples/validate_sources.sh"
if [ "$fail" -ne 0 ]; then
    echo "EXAMPLES_ALL $suites $pass $fail $skip"
    exit 1
fi

run_suite cli-examples "^EXAMPLES_CLI [0-9]+ [0-9]+ 0$" sh "$ROOT/tests/examples/run_examples.sh"
run_suite stdlib-migration "^MODERN_STRING_TEST [0-9]+ [0-9]+ 0$" sh "$ROOT/tests/stdlib_migration/run_modern_string.sh"
run_suite modern-c-ports "^PORTS_MODERN_C [0-9]+ [0-9]+ 0$" sh "$ROOT/examples/modern_c_ports/run.sh"
run_suite gfx-sdl3 "^GFX_SDL3_TEST 1 1 0$" sh "$ROOT/tests/stdlib/gfx_sdl3/run.sh"
run_suite header-self-contained "^HEADER_SELF_CONTAINED [0-9]+ [0-9]+ 0$" sh "$ROOT/tests/stdlib/header_self_contained/run.sh"
run_suite graphics-desktop "^GRAPHICS_DESKTOP [0-9]+ [0-9]+ 0 [0-9]+$" sh "$ROOT/tests/stdlib/graphics_desktop/run.sh"
run_suite cplus-namespace "^CPLUS_NAMESPACE_TEST [0-9]+ [0-9]+ 0$" sh "$ROOT/tests/stdlib/cplus_namespace/run.sh"
run_suite cplus-stl "^CPLUS_STL_ALL [0-9]+ [0-9]+ 0$" sh "$ROOT/tests/cplus_stl/run_all.sh"

echo "--- results (log: $RESULTS)"
cat "$RESULTS"
echo "EXAMPLES_ALL $suites $pass $fail $skip"
[ "$fail" -eq 0 ]
