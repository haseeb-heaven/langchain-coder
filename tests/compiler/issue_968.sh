#!/bin/sh
# Regression test for defect #968.
#
# A method-call argument in print()/println() was emitted unlowered when
# another argument was a printed container (`println("len={} s={}",
# s.length(), s)`), producing invalid C.  The method call must be lowered
# inside the print argument list for every argument shape.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-968.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_968: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"
cat > print_container_method.cp <<'EOF2'
#include "stdlib/ctl/string.hp"
int main(void) {
    string<arena> s = "Hello";
    s.append(", C+!");
    println("len={} s={}", s.length(), s);
    return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" print_container_method.cp -o pcm \
    >log_pcm 2>&1; then
  fail "method-call argument in println with printed string" log_pcm
fi
out=$(./pcm)
[ "$out" = "len=10 s=Hello, C+!" ] || fail "println printed '$out'"

cat > print_vector_method.cp <<'EOF2'
#include "stdlib/ctl/string.hp"
#include "stdlib/ctl/vector.hp"
int main(void) {
    string<arena> s = "abc";
    vector<int, arena> v;
    v.push(1);
    println("{} {}", s.length(), v);
    return 0;
}
EOF2
if ! run_timeout 60 "$CPLUS" print_vector_method.cp -o pvm \
    >log_pvm 2>&1; then
  fail "method-call argument in println with printed vector" log_pvm
fi
out=$(./pvm)
[ "$out" = "3 [1]" ] || fail "vector println printed '$out'"

echo "issue_968: PASS"
exit 0
