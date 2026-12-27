#!/bin/sh
# Regression for issue #813: a normal compile must not write development
# debug output to stderr (or anywhere) when logging is off.
#
# Compiles a trivial program and checks that stderr is empty on a clean build,
# a clean check, and a JSON-diagnostics check. Any unconditional `DBG`,
# `DEBUG` or `TRACE` instrumentation left in the compiler/runtime leaks here.
#
# Usage: CPLUS_BIN=build/c+ sh tests/cli/clean_stderr_test.sh
set -eu

BIN="${CPLUS_BIN:-$PWD/build/c+}"
if [ ! -x "$BIN" ]; then
  echo "clean-stderr: SKIP (no executable at $BIN; set CPLUS_BIN)"
  exit 0
fi

TMP="$(mktemp -d "${TMPDIR:-/tmp}/cplus-cleanstderr.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

cat > "$TMP/hello.cp" <<'EOF'
#include <stdio.h>
int main(void) {
  printf("hello\n");
  return 0;
}
EOF

FAILED=0
note() { printf '%s\n' "$*"; }
ok() { note "PASS $*"; }
bad() { note "FAIL $*"; FAILED=1; }

assert_clean_stderr() { # label, stderr-file
  if [ -s "$2" ]; then
    bad "$1 wrote to stderr: $(head -3 "$2" | tr '\n' '|')"
  else
    ok "$1 stderr clean"
  fi
}

# 1. Normal compile and run, logging disabled by default.
set +e
"$BIN" "$TMP/hello.cp" -o "$TMP/hello" > "$TMP/build.out" 2> "$TMP/build.err"
rc=$?
set -e
[ "$rc" -eq 0 ] && ok "compile exits 0" || bad "compile exited $rc"
assert_clean_stderr "compile" "$TMP/build.err"
if [ "$rc" -eq 0 ]; then
  "$TMP/hello" > "$TMP/hello.out" 2> "$TMP/hello.err"
  [ "$(cat "$TMP/hello.out")" = "hello" ] && ok "program runs" || bad "program output '$(cat "$TMP/hello.out")'"
  assert_clean_stderr "run" "$TMP/hello.err"
fi

# 2. Clean check path.
set +e
"$BIN" -fsyntax-only "$TMP/hello.cp" > "$TMP/check.out" 2> "$TMP/check.err"
rc=$?
set -e
[ "$rc" -eq 0 ] && ok "check exits 0" || bad "check exited $rc"
assert_clean_stderr "check" "$TMP/check.err"

# 3. Machine-readable diagnostics keep stdout to one JSON record; the human
#    status line moves to stderr by contract, so only the documented line may
#    appear there and no debug output may leak.
set +e
"$BIN" -fsyntax-only "$TMP/hello.cp" --diagnostics-format=json \
  > "$TMP/diag.json" 2> "$TMP/diag.err"
rc=$?
set -e
[ "$rc" -eq 0 ] && ok "json check exits 0" || bad "json check exited $rc"
if grep -q '"status": *"PASS"' "$TMP/diag.json"; then
  ok "json record reports PASS"
else
  bad "json record missing PASS status"
fi
if [ "$(wc -l < "$TMP/diag.err" | tr -d ' ')" -le 1 ] &&
   ! grep -qE 'DBG|DEBUG|TRACE|qput' "$TMP/diag.err"; then
  ok "json check stderr carries only the human status line"
else
  bad "json check stderr polluted: $(head -3 "$TMP/diag.err" | tr '\n' '|')"
fi

if grep -qE '(^|[^A-Za-z])(DBG|DEBUG|TRACE|qput)([^A-Za-z]|$)' \
    "$TMP/build.err" "$TMP/check.err" "$TMP/diag.err" 2>/dev/null; then
  bad "debug marker found on stderr"
else
  ok "no debug markers on stderr"
fi

if [ "$FAILED" -ne 0 ]; then
  echo "clean-stderr: FAIL"
  exit 1
fi
echo "clean-stderr: PASS"
