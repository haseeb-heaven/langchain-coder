#!/bin/sh
# Contract test for `c+ --diagnostics-format=json`.
#
# Asserts the machine-readable record that services/api consumes: one JSON
# object on stdout, exit codes unchanged, human output unchanged when the flag
# is absent, and driver disclosures still represented as structured notes.
#
# Usage: CPLUS_BIN=build/c+ sh tests/cli/diagnostics_json_test.sh
set -eu

BIN="${CPLUS_BIN:-$PWD/build/c+}"
if [ ! -x "$BIN" ]; then
  echo "diagnostics-json: SKIP (no executable at $BIN; set CPLUS_BIN)"
  exit 0
fi
if ! command -v python3 >/dev/null 2>&1; then
  echo "diagnostics-json: SKIP (python3 is required to validate JSON)"
  exit 0
fi

TMP="$(mktemp -d "${TMPDIR:-/tmp}/cplus-diagjson.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

cat > "$TMP/ok.cp" <<'EOF'
#include <stdio.h>
int main(void) { printf("ok\n"); return 0; }
EOF

cat > "$TMP/bounds.cp" <<'EOF'
int main(void) {
  int a[4];
  a[5] = 1;
  return 0;
}
EOF

cat > "$TMP/syntax.c" <<'EOF'
int main(void) { return ; }
EOF

FAILED=0
note() { printf '%s\n' "$*"; }
ok() { note "PASS $*"; }
bad() { note "FAIL $*"; FAILED=1; }

json_field() { # file, python expression over `doc`
  python3 - "$1" "$2" <<'PY'
import json, sys
doc = json.load(open(sys.argv[1]))
value = eval(sys.argv[2], {"doc": doc})
print(value if not isinstance(value, (list, dict)) else json.dumps(value))
PY
}

# 1. A clean check: exit 0, PASS, one record on stdout.
set +e
"$BIN" -fsyntax-only "$TMP/ok.cp" --diagnostics-format=json > "$TMP/ok.json" 2> "$TMP/ok.err"
rc=$?
set -e
[ "$rc" -eq 0 ] && ok "clean check exits 0" || bad "clean check exited $rc"
[ "$(json_field "$TMP/ok.json" 'doc["status"]')" = "PASS" ] && ok "clean check status PASS" || bad "clean check status '$(json_field "$TMP/ok.json" 'doc["status"]')'"
[ "$(json_field "$TMP/ok.json" 'len(doc["diagnostics"])')" = "0" ] && ok "clean check has no diagnostics" || bad "clean check reported diagnostics"
[ "$(json_field "$TMP/ok.json" 'doc["schema"]')" = "cplus.diagnostics/1" ] && ok "schema is cplus.diagnostics/1" || bad "unexpected schema"
[ "$(json_field "$TMP/ok.json" 'doc["exit_code"]')" = "0" ] && ok "record carries exit_code 0" || bad "record exit_code mismatch"

# 2. A rejected check: exit 1, FAIL, structured front-end diagnostic.
set +e
"$BIN" -fsyntax-only "$TMP/bounds.cp" --diagnostics-format=json > "$TMP/bad.json" 2> "$TMP/bad.err"
rc=$?
set -e
[ "$rc" -eq 1 ] && ok "rejected check exits 1" || bad "rejected check exited $rc"
[ "$(json_field "$TMP/bad.json" 'doc["status"]')" = "FAIL" ] && ok "rejected check status FAIL" || bad "rejected check status '$(json_field "$TMP/bad.json" 'doc["status"]')'"
[ "$(json_field "$TMP/bad.json" 'doc["diagnostics"][0]["origin"]')" = "cplus_frontend" ] && ok "diagnostic origin is cplus_frontend" || bad "origin '$(json_field "$TMP/bad.json" 'doc["diagnostics"][0]["origin"]')'"
[ -n "$(json_field "$TMP/bad.json" 'doc["diagnostics"][0]["code"]')" ] && ok "diagnostic carries a CPLUS code" || bad "diagnostic has no code"
[ "$(json_field "$TMP/bad.json" 'doc["diagnostics"][0]["line"]')" != "None" ] && ok "diagnostic carries a line number" || bad "diagnostic has no line number"
[ "$(json_field "$TMP/bad.json" 'doc["diagnostics"][0]["message"]')" != "" ] && ok "diagnostic message is not empty" || bad "diagnostic message empty"

# 3. Backend diagnostics are captured, not lost.
set +e
"$BIN" -fsyntax-only "$TMP/syntax.c" --diagnostics-format=json > "$TMP/syntax.json" 2> "$TMP/syntax.err"
rc=$?
set -e
[ "$rc" -ne 0 ] && ok "syntax error exits non-zero ($rc)" || bad "syntax error exited 0"
[ "$(json_field "$TMP/syntax.json" 'doc["status"]')" = "FAIL" ] && ok "syntax error status FAIL" || bad "syntax error status '$(json_field "$TMP/syntax.json" 'doc["status"]')'"
[ -n "$(json_field "$TMP/syntax.json" 'doc["backend_log"]')" ] && ok "backend_log is populated" || bad "backend_log is empty"

# 4. A driver disclosure is a structured note, and the run still succeeds.
set +e
"$BIN" -fsyntax-only "$TMP/ok.cp" --legacy-c --strict --diagnostics-format=json > "$TMP/legacy.json" 2> "$TMP/legacy.err"
rc=$?
set -e
[ "$rc" -eq 0 ] && ok "legacy+strict exits 0" || bad "legacy+strict exited $rc"
python3 - "$TMP/legacy.json" <<'PY' && ok "legacy disclosure carries CPLUS-LEGACY" || bad "legacy disclosure missing"
import json, sys
doc = json.load(open(sys.argv[1]))
codes = [d.get("code") for d in doc["diagnostics"]]
assert "CPLUS-LEGACY" in codes, codes
PY

# 5. Human output is unchanged when the flag is absent.
set +e
"$BIN" -fsyntax-only "$TMP/ok.cp" > "$TMP/human.out" 2>/dev/null
rc=$?
set -e
[ "$rc" -eq 0 ] && ok "human mode exits 0" || bad "human mode exited $rc"
[ "$(cat "$TMP/human.out")" = "check: $TMP/ok.cp ok" ] && ok "human stdout unchanged" || bad "human stdout changed: '$(cat "$TMP/human.out")'"
if grep -q '"schema"' "$TMP/human.out"; then bad "human mode emitted JSON"; else ok "human mode emits no JSON"; fi

# 6. The flag is refused where a record could not be told apart from program output.
set +e
"$BIN" run "$TMP/ok.cp" --diagnostics-format=json > "$TMP/run.out" 2> "$TMP/run.err"
rc=$?
set -e
[ "$rc" -eq 1 ] && ok "run --diagnostics-format is refused" || bad "run --diagnostics-format exited $rc"
grep -q 'cannot be combined with' "$TMP/run.err" && ok "refusal explains why" || bad "refusal message missing"

set +e
"$BIN" -fsyntax-only "$TMP/ok.cp" --diagnostics-format=yaml > /dev/null 2> "$TMP/badfmt.err"
rc=$?
set -e
[ "$rc" -eq 1 ] && ok "unknown format is rejected" || bad "unknown format exited $rc"

# 7. A rejection answered before the compile loop still emits the record with
# the documented exit code (issue #1048). The record is the contract for every
# exit after JSON mode is selected, not just the ones that reach the lowering.
check_failure_record() { # label, json-file, exit-code, expected message
  label="$1"; file="$2"; rc="$3"; needle="$4"
  [ "$rc" -eq 1 ] && ok "$label exits 1" || bad "$label exited $rc"
  if [ ! -s "$file" ]; then
    bad "$label emitted no JSON record"
    return
  fi
  [ "$(json_field "$file" 'doc["schema"]')" = "cplus.diagnostics/1" ] &&
    ok "$label schema" ||
    bad "$label schema '$(json_field "$file" 'doc["schema"]')'"
  [ "$(json_field "$file" 'doc["status"]')" = "FAIL" ] &&
    ok "$label status FAIL" ||
    bad "$label status '$(json_field "$file" 'doc["status"]')'"
  [ "$(json_field "$file" 'doc["exit_code"]')" = "1" ] &&
    ok "$label record exit_code 1" ||
    bad "$label record exit_code '$(json_field "$file" 'doc["exit_code"]')'"
  if python3 - "$file" "$needle" <<'PY'
import json, sys
doc = json.load(open(sys.argv[1]))
msgs = [d.get("message", "") for d in doc["diagnostics"]]
assert any(sys.argv[2] in m for m in msgs), msgs
PY
  then
    ok "$label diagnostic mentions '$needle'"
  else
    bad "$label diagnostic missing '$needle'"
  fi
}

set +e
"$BIN" --diagnostics-format=json -fsyntax-only "$TMP/absent.cp" \
  > "$TMP/absent.json" 2> "$TMP/absent.err"
rc=$?
set -e
check_failure_record "missing input" "$TMP/absent.json" "$rc" "cannot read"
[ "$(json_field "$TMP/absent.json" 'doc["input"]')" = "$TMP/absent.cp" ] &&
  ok "missing input record names the input" ||
  bad "missing input record input '$(json_field "$TMP/absent.json" 'doc["input"]')'"
[ "$(json_field "$TMP/absent.json" 'doc["command"]')" = "check" ] &&
  ok "missing input record names the command" ||
  bad "missing input record command '$(json_field "$TMP/absent.json" 'doc["command"]')'"

set +e
"$BIN" --diagnostics-format=json --sanitize=address,memory -fsyntax-only "$TMP/ok.cp" \
  > "$TMP/san.json" 2> "$TMP/san.err"
rc=$?
set -e
check_failure_record "sanitizer conflict" "$TMP/san.json" "$rc" \
  "unsupported sanitizer combination"

set +e
"$BIN" --diagnostics-format=json --bogus-flag "$TMP/ok.cp" \
  > "$TMP/option.json" 2> "$TMP/option.err"
rc=$?
set -e
check_failure_record "unknown option" "$TMP/option.json" "$rc" "unknown option"
[ "$(json_field "$TMP/option.json" 'doc["input"]')" = "$TMP/ok.cp" ] &&
  ok "unknown option record names the input" ||
  bad "unknown option record input '$(json_field "$TMP/option.json" 'doc["input"]')'"

set +e
"$BIN" --diagnostics-format=json > "$TMP/noinput.json" 2> "$TMP/noinput.err"
rc=$?
set -e
check_failure_record "no input files" "$TMP/noinput.json" "$rc" "no input files"

if [ "$FAILED" -ne 0 ]; then
  echo "diagnostics-json: FAIL"
  exit 1
fi
echo "diagnostics-json: PASS"
