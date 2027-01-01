#!/bin/sh
# Contract test for the machine-readable version output:
#   c+ --version --format=json
#
# Asserts the documented `cplus.version/1` schema and that the default human
# `--version` output is unchanged byte for byte.
#
# Usage: CPLUS_BIN=build/c+ sh tests/cli/version_json_test.sh
set -eu

BIN="${CPLUS_BIN:-$PWD/build/c+}"
if [ ! -x "$BIN" ]; then
  echo "version-json: SKIP (no executable at $BIN; set CPLUS_BIN)"
  exit 0
fi
if ! command -v python3 >/dev/null 2>&1; then
  echo "version-json: SKIP (python3 is required to validate JSON)"
  exit 0
fi

TMP="$(mktemp -d "${TMPDIR:-/tmp}/cplus-versionjson.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

FAILED=0
note() { printf '%s\n' "$*"; }
ok() { note "PASS $*"; }
bad() { note "FAIL $*"; FAILED=1; }

# 1. The default human output stays byte-identical.
cat > "$TMP/human.expected" <<'EOF'
C+ 0.4.0-alpha
Language: C+ (C with memory safety, deterministic RAII, lightweight classes)
Backend: host Clang/LLVM
EOF
set +e
"$BIN" --version > "$TMP/human.out" 2> "$TMP/human.err"
rc=$?
set -e
[ "$rc" -eq 0 ] && ok "--version exits 0" || bad "--version exited $rc"
if cmp -s "$TMP/human.expected" "$TMP/human.out"; then
  ok "--version human output unchanged"
else
  bad "--version human output changed"
fi

# 2. The JSON form is one object with the documented schema.
set +e
"$BIN" --version --format=json > "$TMP/version.json" 2> "$TMP/version.err"
rc=$?
set -e
[ "$rc" -eq 0 ] && ok "--version --format=json exits 0" || bad "--version --format=json exited $rc"
[ ! -s "$TMP/version.err" ] && ok "json form writes nothing to stderr" || bad "json form wrote to stderr"

python3 - "$TMP/version.json" "$TMP/human.out" <<'PY' && ok "json schema is cplus.version/1" || bad "json schema check failed"
import json, re, sys
raw = open(sys.argv[1], "rb").read()
assert raw.endswith(b"\n"), "missing trailing newline"
assert raw.count(b"\n") == 1, "expected a single JSON line"
doc = json.loads(raw.decode("utf-8"))
assert isinstance(doc, dict)
assert doc["schema"] == "cplus.version/1", doc
human = open(sys.argv[2], "r", encoding="utf-8").read().splitlines()[0]
assert human.startswith("C+ "), human
version = human[len("C+ "):]
assert doc["compiler_version"] == version, doc
assert doc["language_version"] == version, doc
assert isinstance(doc["target_triple"], str) and doc["target_triple"], doc
assert doc["git_sha"] is None or re.fullmatch(r"[0-9a-f]{7,40}", doc["git_sha"]), doc
assert doc["build_id"] is None or isinstance(doc["build_id"], str), doc
PY

[ "$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["target_triple"])' "$TMP/version.json")" != "" ] &&
  ok "target_triple populated" || bad "target_triple empty"

# 3. `--format json` (space form) and `--json` agree with the canonical form.
set +e
"$BIN" --version --format json > "$TMP/space.json" 2>/dev/null
rc=$?
set -e
[ "$rc" -eq 0 ] && cmp -s "$TMP/version.json" "$TMP/space.json" &&
  ok "--version --format json matches" || bad "--version --format json differs"

set +e
"$BIN" --version --json > "$TMP/short.json" 2>/dev/null
rc=$?
set -e
[ "$rc" -eq 0 ] && cmp -s "$TMP/version.json" "$TMP/short.json" &&
  ok "--version --json matches" || bad "--version --json differs"

# 4. Unknown formats are rejected, not silently treated as human output.
set +e
"$BIN" --version --format=yaml > "$TMP/bad.out" 2> "$TMP/bad.err"
rc=$?
set -e
[ "$rc" -eq 1 ] && ok "unknown format is rejected" || bad "unknown format exited $rc"
grep -q 'expected json' "$TMP/bad.err" && ok "rejection explains why" || bad "rejection message missing"

if [ "$FAILED" -ne 0 ]; then
  echo "version-json: FAIL"
  exit 1
fi
echo "version-json: PASS"
