#!/bin/sh
# Regression test for defect #1038.
#
# A class object declared at file scope, or a comma-separated declarator list
# (`Counter a, b;`), must run its zero-argument constructor / field
# initializers just like a single block-scope object.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-1038.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_1038: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"

cat > global_ctor.cp <<'EOF2'
#include <stdio.h>
class Counter {
public:
    int value;
    Counter(void) { this->value = 42; }
    int get(void) { return this->value; }
};
Counter global_counter;
int main(void) {
    printf("global=%d\n", global_counter.get());
    return 0;
}
EOF2

cat > field_init.cp <<'EOF2'
#include <stdio.h>
class C { public: int x = 5; };
C g;
int main(void) {
    C l;
    printf("global=%d local=%d\n", g.x, l.x);
    return 0;
}
EOF2

cat > multi_local.cp <<'EOF2'
#include <stdio.h>
class Counter {
public:
    int value;
    Counter(void) { this->value = 7; }
    int get(void) { return this->value; }
};
int main(void) {
    Counter a, b;
    printf("local=%d,%d\n", a.get(), b.get());
    return 0;
}
EOF2

cat > multi_global.cp <<'EOF2'
#include <stdio.h>
class Counter {
public:
    int value;
    Counter(void) { this->value = 9; }
    int get(void) { return this->value; }
};
Counter a, b;
int main(void) {
    printf("global=%d,%d\n", a.get(), b.get());
    return 0;
}
EOF2

check() {
  src=$1
  bin=$2
  want=$3
  mode=$4
  if [ "$mode" = strict ]; then
    if ! run_timeout 60 "$CPLUS" --strict --no-werror "$src" -O0 \
        --sanitize=none -o "$bin" >"$bin.log" 2>&1; then
      fail "$src (strict) failed to compile" "$bin.log"
    fi
  else
    if ! run_timeout 60 "$CPLUS" --no-werror "$src" -O0 \
        --sanitize=none -o "$bin" >"$bin.log" 2>&1; then
      fail "$src (default) failed to compile" "$bin.log"
    fi
  fi
  out=$(./"$bin")
  [ "$out" = "$want" ] || fail "$src ($mode) printed '$out', want '$want'"
}

for mode in default strict; do
  check global_ctor.cp "gc_$mode" "global=42" "$mode"
  check field_init.cp "fi_$mode" "global=5 local=5" "$mode"
  check multi_local.cp "ml_$mode" "local=7,7" "$mode"
  check multi_global.cp "mg_$mode" "global=9,9" "$mode"
done

echo "issue_1038: PASS"
exit 0
