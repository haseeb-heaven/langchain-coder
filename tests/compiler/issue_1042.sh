#!/bin/sh
# Regression test for defect #1042.
#
# In a CRLF file a backslash-CRLF splice inside a string literal is one
# phase-2 line continuation, so `"ab\<CRLF>cd"` has extent 5 (4 chars + NUL)
# and `.len` must agree instead of counting the CR as an escape and the LF
# as a data character.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
T=$(mktemp -d "${TMPDIR:-/tmp}/cplus-issue-1042.XXXXXX")
trap 'rm -rf "$T"' EXIT

if command -v timeout >/dev/null 2>&1; then
  run_timeout() { timeout "$@"; }
else
  run_timeout() { shift; "$@"; }
fi

fail() {
  echo "issue_1042: FAIL ($1)"
  shift
  [ $# -gt 0 ] && tail -8 "$@" 2>/dev/null
  exit 1
}

cd "$T" || fail "setup"

printf '#include <stdio.h>\r\nint main(void) {\r\n    char s[] = "ab\\\r\ncd";\r\n    printf("sizeof=%%zu len=%%d s=%%s\\n", sizeof(s), (int)s.len, s);\r\n    return 0;\r\n}\r\n' > crlf_splice.cp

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
  check crlf_splice.cp "crlf_$mode" "sizeof=5 len=5 s=abcd" "$mode"
done

echo "issue_1042: PASS"
exit 0
