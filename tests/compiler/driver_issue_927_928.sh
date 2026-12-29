#!/bin/sh
# Regression tests for driver defects #927 and #928.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-driver2.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "driver_issue_927_928: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

# --- #927: STRICT accepts object link inputs -------------------------------
mkdir -p "$T/927" && cd "$T/927" || fail "927 setup"
cat > lib.cp <<'EOF'
int add(int a, int b) { return a + b; }
EOF
cat > main.cp <<'EOF'
#include <stdio.h>
int add(int a, int b);
int main(void) { printf("%d\n", add(2, 3)); return 0; }
EOF
run_timeout 60 "$CPLUS" --strict -c lib.cp -o lib.o >log1 2>&1 ||
  fail "927: strict -c lib.cp" log1
run_timeout 60 "$CPLUS" --strict -c main.cp -o main.o >log2 2>&1 ||
  fail "927: strict -c main.cp" log2
if ! run_timeout 60 "$CPLUS" --strict main.o lib.o -o app >log3 2>&1; then
  fail "927: strict link rejected object inputs" log3
fi
out=$(./app)
[ "$out" = "5" ] || fail "927: linked app printed '$out'"
# An archive has no interface manifest: STRICT must reject it unless trusted.
ar rcs libadd.a lib.o || fail "927: ar failed"
if run_timeout 60 "$CPLUS" --strict main.o libadd.a -o app_a >log4 2>&1; then
  fail "927: STRICT linked unchecked archive"
fi
grep -q "CPLUS-ABI" log4 || fail "927: archive rejection lacked CPLUS-ABI diagnostic"
if ! CPLUS_TRUSTED_ABI_OBJECTS=libadd.a run_timeout 60 "$CPLUS" --strict \
    main.o libadd.a -o app_t >log5 2>&1; then
  fail "927: trusted archive link failed" log5
fi
out=$(./app_t)
[ "$out" = "5" ] || fail "927: trusted archive app printed '$out'"

# --- #928: multi-file -c writes per-TU sidecars and manifests ---------------
mkdir -p "$T/928" && cd "$T/928" || fail "928 setup"
cat > a.cp <<'EOF'
#include <stdlib.h>
void free_it(void *p) { free(p); }
EOF
cat > b.cp <<'EOF'
#include <stdlib.h>
void *make_thing(void) { return malloc(sizeof(int)); }
EOF
cat > main.cp <<'EOF'
#include <stdlib.h>
void free_it(void *p);
int main(void) {
    int *p = malloc(sizeof(int));
    *p = 5;
    free_it(p);
    return *p;
}
EOF
run_timeout 60 "$CPLUS" -c a.cp b.cp >log1 2>&1 || fail "928: multi -c" log1
[ -f a.o ] && [ -f b.o ] || fail "928: objects missing"
[ -f a.o.cplus-summary ] || fail "928: a.o.cplus-summary missing"
[ -f b.o.cplus-summary ] || fail "928: b.o.cplus-summary missing"
grep -q "free_it" a.o.cplus-summary || fail "928: a.o.cplus-summary lacks a.cp effects"
grep -q "make_thing" b.o.cplus-summary || fail "928: b.o.cplus-summary lacks b.cp effects"
[ -f b.o.cplus-interface ] || fail "928: b.o.cplus-interface missing"
run_timeout 60 "$CPLUS" -fsyntax-only main.cp a.o >log2 2>&1
rc=$?
[ "$rc" -ne 0 ] || fail "928: use-after-free hidden by wrong sidecar"

echo "driver_issue_927_928: PASS"
exit 0
