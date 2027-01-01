#!/bin/sh
# Regression for issue #1049: the STL prelude the driver adds for programs that
# include the C+ standard headers must not shift diagnostic line numbers or the
# printed source snippet.
#
# Usage: CPLUS_BIN=build/c+ sh tests/cli/stl_line_numbers_test.sh
set -eu

BIN="${CPLUS_BIN:-$PWD/build/c+}"
if [ ! -x "$BIN" ]; then
  echo "stl-line-numbers: SKIP (no executable at $BIN; set CPLUS_BIN)"
  exit 0
fi
if ! command -v python3 >/dev/null 2>&1; then
  echo "stl-line-numbers: SKIP (python3 is required to validate JSON)"
  exit 0
fi

TMP="$(mktemp -d "${TMPDIR:-/tmp}/cplus-stlline.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

cat > "$TMP/stl_line.cp" <<'EOF'
#include "stdlib/ctl/array.hp"
int main(void) {
    array<int, 2, stack> a = {1, 2};
    a[5] = 1;
    return 0;
}
EOF

cat > "$TMP/cplus_comment.cp" <<'EOF'
/* cplus/array.h */
int main(void) {
    int a[2] = {1, 2};
    a[5] = 1;
    return 0;
}
EOF

FAILED=0
note() { printf '%s\n' "$*"; }
ok() { note "PASS $*"; }
bad() { note "FAIL $*"; FAILED=1; }

# 1. Text form: the bounds error is on line 4 and shows that line's snippet.
set +e
"$BIN" -fsyntax-only "$TMP/stl_line.cp" > "$TMP/text.out" 2>&1
rc=$?
set -e
[ "$rc" -eq 1 ] && ok "text run exits 1" || bad "text run exited $rc"
if grep -q 'stl_line.cp:4:' "$TMP/text.out"; then
  ok "text diagnostic reports line 4"
else
  bad "text diagnostic line wrong: $(grep -o 'stl_line.cp:[0-9]*:[0-9]*' "$TMP/text.out" | sort -u | tr '\n' ' ')"
fi
if grep -q 'stl_line.cp:5:' "$TMP/text.out"; then
  bad "text diagnostic still shifted to line 5"
else
  ok "text diagnostic not shifted"
fi
grep -q 'a\[5\] = 1;' "$TMP/text.out" &&
  ok "text snippet shows the offending line" ||
  bad "text snippet missing 'a[5] = 1;'"

# 2. JSON form: the record carries the same line.
set +e
"$BIN" -fsyntax-only "$TMP/stl_line.cp" --diagnostics-format=json \
  > "$TMP/json.out" 2> "$TMP/json.err"
rc=$?
set -e
[ "$rc" -eq 1 ] && ok "json run exits 1" || bad "json run exited $rc"
if python3 - "$TMP/json.out" <<'PY'
import json, sys
doc = json.load(open(sys.argv[1]))
bounds = [d for d in doc["diagnostics"] if "out of bounds" in d.get("message", "")]
assert bounds, doc["diagnostics"]
lines = [d.get("line") for d in bounds]
assert all(line == 4 for line in lines), list(zip(lines, [d["message"] for d in bounds]))
PY
then
  ok "json diagnostics report line 4"
else
  bad "json diagnostics wrong line"
fi

# 3. A later `cplus/` occurrence is not a place to insert a line either.
set +e
"$BIN" -fsyntax-only "$TMP/cplus_comment.cp" > "$TMP/comment.out" 2>&1
rc=$?
set -e
[ "$rc" -eq 1 ] && ok "comment-source run exits 1" || bad "comment-source run exited $rc"
if grep -q 'cplus_comment.cp:4:' "$TMP/comment.out"; then
  ok "diagnostic after a cplus/ line reports line 4"
else
  bad "diagnostic after a cplus/ line wrong: $(grep -o 'cplus_comment.cp:[0-9]*:[0-9]*' "$TMP/comment.out" | sort -u | tr '\n' ' ')"
fi
if grep -q 'cplus_comment.cp:5:' "$TMP/comment.out"; then
  bad "diagnostic after a cplus/ line shifted to line 5"
else
  ok "diagnostic after a cplus/ line not shifted"
fi

if [ "$FAILED" -ne 0 ]; then
  echo "stl-line-numbers: FAIL"
  exit 1
fi
echo "stl-line-numbers: PASS"
