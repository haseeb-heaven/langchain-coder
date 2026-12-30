#!/bin/sh
# Regression test for defect #972.
#
# A local modified inside a `try` block must hold its updated value in the
# catch handler at every optimisation level.  The setjmp/longjmp lowering used
# to let Clang at -O2/-O3 keep the pre-setjmp value, so the catch handler read
# a stale local; at -O0 the same program was correct.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-972.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_972: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"

cat > exc_min.cp <<'EOF2'
#include <stdio.h>
static void boom(void) { throw 7; }
int main(void) {
    int x = 0;
    try {
        x = 1;
        boom();
    } catch (Exception e) {
        printf("x=%d code=%d\n", x, e.code);
    }
    return 0;
}
EOF2

for opt in -O0 -O2 -O3; do
  tag=$(echo "$opt" | tr -d '-')
  if ! run_timeout 60 "$CPLUS" "$opt" --sanitize=none exc_min.cp \
      -o "exc_$tag" >"log_$tag" 2>&1; then
    fail "compilation failed at $opt" "log_$tag"
  fi
  out=$(./"exc_$tag")
  [ "$out" = "x=1 code=7" ] ||
    fail "stale try local in catch at $opt: got '$out'" "log_$tag"
done

# Several locals, a pointer variable and aggregate members updated in the try
# block must all be visible in the handler.
cat > exc_more.cp <<'EOF2'
#include <stdio.h>
struct Pair { int a; int b; };
static void boom(void) { throw 7; }
int main(void) {
    int before = 111, after = 0;
    int *p = &after;
    int arr[2] = {0, 0};
    struct Pair s = {0, 0};
    try {
        before = 1;
        p = &before;
        *p = 2;
        arr[1] = 3;
        s.b = 4;
        after = 5;
        boom();
    } catch (Exception e) {
        printf("%d %d %d %d %d %d\n", before, after, *p, arr[1], s.b, e.code);
    }
    return 0;
}
EOF2

for opt in -O0 -O2; do
  tag=$(echo "$opt" | tr -d '-')
  if ! run_timeout 60 "$CPLUS" "$opt" --sanitize=none exc_more.cp \
      -o "more_$tag" >"log_more_$tag" 2>&1; then
    fail "aggregate test failed to compile at $opt" "log_more_$tag"
  fi
  out=$(./"more_$tag")
  [ "$out" = "2 5 2 3 4 7" ] ||
    fail "stale locals at $opt: got '$out'" "log_more_$tag"
done

# A --auto-runtime bounds trap caught inside try keeps the local value too.
cat > exc_trap.cp <<'EOF2'
#include <stdio.h>
int main(int argc, char **argv) {
    (void)argv;
    int a[4] = {1, 2, 3, 4};
    int x = 0;
    int i = argc + 9;
    try {
        x = 1;
        printf("%d\n", a[i]);
    } catch (Exception e) {
        printf("x=%d code=%d\n", x, e.code);
    }
    return 0;
}
EOF2

for opt in -O0 -O2; do
  tag=$(echo "$opt" | tr -d '-')
  if ! run_timeout 60 "$CPLUS" --auto-runtime "$opt" --sanitize=none \
      exc_trap.cp -o "trap_$tag" >"log_trap_$tag" 2>&1; then
    fail "auto-runtime trap test failed to compile at $opt" "log_trap_$tag"
  fi
  out=$(./"trap_$tag" 2>/dev/null)
  [ "$out" = "x=1 code=101" ] ||
    fail "stale local after bounds trap at $opt: got '$out'" "log_trap_$tag"
done

# C+ class methods lower with a `#line` directive between the parameter list
# and the body brace; the no-opt marker must still attach to the method.
cat > exc_method.cp <<'EOF2'
#include <stdio.h>
static void boom(void) { throw 5; }
class C {
public:
    int run(void) {
        int x = 0;
        try { x = 1; boom(); } catch (Exception e) { printf("x=%d code=%d\n", x, e.code); }
        return x;
    }
};
int main(void) { C c; int r = c.run(); printf("ret=%d\n", r); return 0; }
EOF2

for opt in -O0 -O2 -O3; do
  tag=$(echo "$opt" | tr -d '-')
  if ! run_timeout 60 "$CPLUS" "$opt" --sanitize=none exc_method.cp \
      -o "method_$tag" >"log_method_$tag" 2>&1; then
    fail "method test failed to compile at $opt" "log_method_$tag"
  fi
  out=$(./"method_$tag")
  expected="x=1 code=5
ret=1"
  [ "$out" = "$expected" ] ||
    fail "stale method local at $opt: got '$out'" "log_method_$tag"
done

echo "issue_972: PASS"
