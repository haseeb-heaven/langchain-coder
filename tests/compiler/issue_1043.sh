#!/bin/sh
# Regression test for #1043: the driver evaluates `#if` / `#elif` constant
# expressions with the preprocessor's operator precedence instead of trusting
# the leading literal, so a `.hp` include in the branch that is actually taken
# (`#if 0 || USE_MODERN`, the `#else` of `#if 1 && 0`) is still lowered.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue1043.XXXXXX")
trap 'rm -rf "$T"' EXIT
cd "$T" || exit 1

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_1043: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -12 "$@" 2>/dev/null
  exit 1
}

cat > helper.hp <<'EOF'
int *nothing(void) { return nullptr; }
EOF

# not_cplus.hp cannot survive lowering: it is only ever referenced from a
# branch the preprocessor definitely drops, so lowering it is a defect.
cat > not_cplus.hp <<'EOF'
this is not C+ at all ;;;
EOF

# expect_compiles <name> <source> [extra c+ args...]
expect_compiles() {
  name=$1
  src=$2
  shift 2
  printf '%s\n' "$src" > "$name.cp"
  if ! run_timeout 120 "$CPLUS" --no-werror "$name.cp" "$@" -o "$name" \
      >"$name.log" 2>&1; then
    fail "$name: compilation failed" "$name.log"
  fi
}

PROGRAM='#include <stdio.h>
#if 0 || USE_MODERN
#include "helper.hp"
#endif
int main(void) { printf("%p\n", (void *)nothing()); return 0; }'
expect_compiles or_active "$PROGRAM" -DUSE_MODERN=1
out=$(./or_active)
case "$out" in
0x0 | "(nil)")
  ;;
*) fail "or_active: unexpected output '$out'" ;;
esac

# Without the definition `0 || USE_MODERN` is false, so the branch really is
# dropped and `nothing` is undeclared: the driver must not force the include.
printf '%s\n' "$PROGRAM" > or_undefined.cp
if run_timeout 120 "$CPLUS" --no-werror or_undefined.cp -o or_undefined \
    >or_undefined.log 2>&1; then
  fail "or_undefined: dead branch was compiled"
fi
grep -q "undeclared function 'nothing'" or_undefined.log ||
  fail "or_undefined: unexpected diagnostic" or_undefined.log

# `#if 1 && 0` is false, so the `#else` branch is the live one.
AND_ELSE='#include <stdio.h>
#if 1 && 0
int never_used(void) { return 0; }
#else
#include "helper.hp"
#endif
int main(void) { printf("%p\n", (void *)nothing()); return 0; }'
expect_compiles and_else "$AND_ELSE"
out=$(./and_else)
case "$out" in
0x0 | "(nil)")
  ;;
*) fail "and_else: unexpected output '$out'" ;;
esac

# `#elif` conditions go through the same evaluation.
ELIF='#include <stdio.h>
#if 0
int first_branch(void) { return 0; }
#elif 0 || USE_MODERN
#include "helper.hp"
#endif
int main(void) { printf("%p\n", (void *)nothing()); return 0; }'
expect_compiles elif_active "$ELIF" -DUSE_MODERN=1

# Definitely-false expressions keep their includes skipped, so a header the
# frontend cannot lower is never touched.
DROPPED='int main(void) { return 0; }
#if 1 - 1
#include "not_cplus.hp"
#endif
#if 0 ? 1 : 0
#include "not_cplus.hp"
#endif
#if 1 && 0
#include "not_cplus.hp"
#endif'
expect_compiles dropped_branches "$DROPPED"

# Positive control: a plain literal condition still works.
expect_compiles literal_one 'int main(void) { return 0; }
#if 1
#include "helper.hp"
#endif'

echo "issue_1043: PASS"
exit 0
