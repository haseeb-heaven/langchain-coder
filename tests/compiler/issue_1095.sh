#!/bin/sh
# Regression test for #1095: a #if branch with a decimal literal above INT_MAX
# must compile (no uncaught std::out_of_range from std::stoi in the null-macro
# pass).
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue1095.XXXXXX")
trap 'rm -rf "$T"' EXIT
cd "$T" || exit 1

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_1095: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -12 "$@" 2>/dev/null
  exit 1
}

cat > helper.hp <<'EOF'
int *nothing(void) { return nullptr; }
EOF

cat > not_cplus.hp <<'EOF'
this is not C+ at all ;;;
EOF

# expect_compiles <name> <source>
expect_compiles() {
  name=$1
  src=$2
  printf '%s\n' "$src" > "$name.cp"
  if ! run_timeout 120 "$CPLUS" --no-werror "$name.cp" -o "$name" \
      >"$name.log" 2>&1; then
    fail "$name: compilation failed" "$name.log"
  fi
}

# The repro from the issue: no crash, exit 0.
expect_compiles int_max_plus_one 'int main(void) { return 0; }
#if 2147483648
#endif'

expect_compiles huge_condition 'int main(void) { return 0; }
#if 9999999999
#endif
#if 4294967295 > 0
#endif
#if 2147483648 > 0
#endif'

# The live branch of a large nonzero condition is still lowered.
LIVE='#if 2147483648
#include "helper.hp"
#endif
int main(void) { return nothing() == nullptr ? 0 : 1; }'
expect_compiles live_branch "$LIVE"
run_timeout 60 ./live_branch || fail "live_branch: program exited nonzero"

# Control: a zero literal is false, so its include is skipped.
ZERO='int main(void) { return 0; }
#if 0
#include "not_cplus.hp"
#endif
#if 0000000000
#include "not_cplus.hp"
#endif'
expect_compiles zero_control "$ZERO"

# Control: INT_MAX itself still compiles.
expect_compiles int_max 'int main(void) { return 0; }
#if 2147483647
#endif'

echo "issue_1095: PASS"
exit 0
