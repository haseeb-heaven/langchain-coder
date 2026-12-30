#!/bin/sh
# Regression test for defect #970.
#
# Rebinding a managed pointer to the result of a realloc (`p = r;`) must not
# rewrite a subscript on `p` that appears earlier in the function with the
# later realloc's extent, which named `r` before its declaration and failed to
# compile in every mode.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-970.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_970: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"
cat > realloc_bounds.cp <<'EOF2'
#include <stdlib.h>
#include <cplus/cplus.h>
int main(void) {
    unsigned char *p = (unsigned char*)malloc(16);
    for (int i = 0; i < 16; i++) p[i] = (unsigned char)i;
    unsigned char *r = (unsigned char*)realloc(p, 8);
    if (r == (unsigned char*)0) return 2;
    p = r;
    p[0] = 2;
    free(p);
    return 0;
}
EOF2
for mode in --default --strict --sanitize=none; do
  tag=$(printf '%s' "$mode" | sed 's/[-=]//g')
  if ! run_timeout 60 "$CPLUS" "$mode" realloc_bounds.cp -o "rb_$tag" \
      >"log_$tag" 2>&1; then
    fail "realloc rebind rejected in $mode mode" "log_$tag"
  fi
  run_timeout 30 "./rb_$tag"
  rc=$?
  [ "$rc" -eq 0 ] || fail "realloc rebind exited $rc in $mode mode"
done

echo "issue_970: PASS"
exit 0
