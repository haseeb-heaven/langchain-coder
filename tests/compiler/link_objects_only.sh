#!/bin/sh
# Issue #881: object files given as the sole inputs must link as a normal
# separate-compilation step; a genuinely empty invocation still gets usage.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d)
if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

trap 'rm -rf "$T"' EXIT

cat > "$T/link_a.cp" <<'EOF'
int addone(int x) { return x + 1; }
EOF
cat > "$T/link_b.cp" <<'EOF'
#include <stdio.h>
int addone(int x);
int main(void) { printf("%d\n", addone(41)); return 0; }
EOF

if ! run_timeout 30 "$CPLUS" --no-sanitize -c "$T/link_a.cp" \
      -o "$T/link_a.o" >"$T/compile_a.log" 2>&1; then
    echo "link_objects_only: FAIL (compile link_a)"; tail -8 "$T/compile_a.log"; exit 1
fi
if ! run_timeout 30 "$CPLUS" --no-sanitize -c "$T/link_b.cp" \
      -o "$T/link_b.o" >"$T/compile_b.log" 2>&1; then
    echo "link_objects_only: FAIL (compile link_b)"; tail -8 "$T/compile_b.log"; exit 1
fi

if ! run_timeout 30 "$CPLUS" --no-sanitize "$T/link_a.o" "$T/link_b.o" \
      -o "$T/app" >"$T/link.log" 2>&1; then
    echo "link_objects_only: FAIL (link object-only inputs)"
    tail -8 "$T/link.log"
    exit 1
fi
out=$("$T/app")
if [ "$out" != "42" ]; then
    echo "link_objects_only: FAIL (expected 42, got '$out')"
    exit 1
fi

run_timeout 10 "$CPLUS" >"$T/empty.log" 2>&1
empty_rc=$?
if [ "$empty_rc" -ne 1 ]; then
    echo "link_objects_only: FAIL (empty invocation exit $empty_rc, expected 1)"
    exit 1
fi
if ! grep -q 'usage: c+ \[options\] file' "$T/empty.log"; then
    echo "link_objects_only: FAIL (empty invocation did not print usage)"
    exit 1
fi

echo "link_objects_only: PASS"
exit 0
