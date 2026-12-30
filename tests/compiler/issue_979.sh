#!/bin/sh
# Regression test for defect #979.
#
# A local modified inside a try block must hold its updated value in the catch
# handler at every optimisation level even when the try is the single-statement
# body of if/while/for/do.  The no-opt function marker used to require a
# preceding '{', '}', ';', ':' or 'else', so a control-statement header ')' or
# 'do' left the enclosing function optimised and Clang read a stale local.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-979.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_979: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"

cat > try_if.cp <<'EOF2'
#include <stdio.h>
static void boom(void) { throw 7; }
int main(int argc, char **argv) {
    (void)argv;
    int x = 0;
    if (argc > 0)
        try { x = 1; boom(); } catch (Exception e) { printf("if x=%d code=%d\n", x, e.code); }
    return 0;
}
EOF2

cat > try_while.cp <<'EOF2'
#include <stdio.h>
static void boom(void) { throw 7; }
int main(void) {
    int x = 0;
    while (x == 0)
        try { x = 1; boom(); } catch (Exception e) { printf("while x=%d code=%d\n", x, e.code); }
    return 0;
}
EOF2

cat > try_for.cp <<'EOF2'
#include <stdio.h>
static void boom(void) { throw 7; }
int main(void) {
    int x = 0;
    for (int once = 1; once; once = 0)
        try { x = 1; boom(); } catch (Exception e) { printf("for x=%d code=%d\n", x, e.code); }
    return 0;
}
EOF2

cat > try_do.cp <<'EOF2'
#include <stdio.h>
static void boom(void) { throw 7; }
int main(void) {
    int x = 0;
    do
        try { x = 1; boom(); } catch (Exception e) { printf("do x=%d code=%d\n", x, e.code); }
    while (0);
    return 0;
}
EOF2

for form in if while for do; do
  for opt in -O0 -O2 -O3; do
    tag=$(echo "$opt" | tr -d '-')
    if ! run_timeout 60 "$CPLUS" "$opt" --sanitize=none "try_$form.cp" \
        -o "run_${form}_$tag" >"log_${form}_$tag" 2>&1; then
      fail "compilation failed for $form at $opt" "log_${form}_$tag"
    fi
    out=$(./"run_${form}_$tag")
    [ "$out" = "$form x=1 code=7" ] ||
      fail "stale try local in $form body at $opt: got '$out'" "log_${form}_$tag"
  done
done

# A control header produced by a macro hides the if/while/for keyword from the
# token scan; the try statement itself must still mark the enclosing function.
cat > try_macro.cp <<'EOF2'
#include <stdio.h>
#define CHECK(c) if (c)
#define ELSE_CHECK(c) else if (c)
static void boom(void) { throw 7; }
int main(int argc, char **argv) {
    (void)argv;
    int x = 0;
    CHECK(argc > 0)
        try { x = 1; boom(); } catch (Exception e) { printf("macro-if x=%d code=%d\n", x, e.code); }
    int y = 0;
    if (0)
        ;
    ELSE_CHECK(argc > 0)
        try { y = 1; boom(); } catch (Exception e) { printf("macro-else x=%d code=%d\n", y, e.code); }
    return 0;
}
EOF2

for opt in -O0 -O2 -O3; do
  tag=$(echo "$opt" | tr -d '-')
  if ! run_timeout 60 "$CPLUS" "$opt" --sanitize=none try_macro.cp \
      -o "run_macro_$tag" >"log_macro_$tag" 2>&1; then
    fail "compilation failed for macro control header at $opt" "log_macro_$tag"
  fi
  out=$(./"run_macro_$tag")
  expected="macro-if x=1 code=7
macro-else x=1 code=7"
  [ "$out" = "$expected" ] ||
    fail "stale try local after macro control header at $opt: got '$out'" "log_macro_$tag"
done

echo "issue_979: PASS"
