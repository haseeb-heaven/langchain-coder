#!/bin/sh
# Proof runner: independent modern-C+ ports of the inspiration language sample
# workloads.  Rebuilds every binary from committed source with the C+ compiler
# in default (modern C+) mode, runs it with a bounded timeout, and diffs stdout
# byte-for-byte against expected/.  No Python, no || true.
# Prints: PORTS_MODERN_C <cases> <pass> <fail>.  Exit 0 == all pass.
set -u
D=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$D/../bounded.sh"

cd "$D" || exit 2
export PATH=/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin
unset SDKROOT
ROOT=$(CDPATH= cd -- "$D/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
[ -x "$CPLUS" ] || { echo "PORTS_MODERN_C FAIL compiler not found: $CPLUS"; exit 1; }
mkdir -p "$D/bin" || exit 2
pass=0; fail=0; cases=0

for src in "$D"/*.cp; do
    name=$(basename "$src" .cp)
    cases=$((cases + 1))
    if ! bounded 120 "$CPLUS" "$src" --default --no-werror --sanitize=none \
            -I"$D" -o "$D/bin/$name" >"$D/bin/$name.build.log" 2>&1; then
        echo "PORTS_MODERN_C FAIL build $name"; fail=$((fail + 1)); continue
    fi
    if ! bounded 20 "$D/bin/$name" >"$D/bin/$name.out" 2>"$D/bin/$name.err"; then
        echo "PORTS_MODERN_C FAIL run $name"; fail=$((fail + 1)); continue
    fi
    if [ -s "$D/bin/$name.err" ]; then
        echo "PORTS_MODERN_C FAIL stderr $name"; fail=$((fail + 1)); continue
    fi
    if diff -u "$D/expected/$name.txt" "$D/bin/$name.out" >"$D/bin/$name.diff" 2>&1; then
        pass=$((pass + 1))
    else
        echo "PORTS_MODERN_C FAIL diff $name"; tail -6 "$D/bin/$name.diff"; fail=$((fail + 1))
    fi
done

echo "PORTS_MODERN_C $cases $pass $fail"
[ "$fail" -eq 0 ]
