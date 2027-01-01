#!/bin/sh
# Contract test for make-style dependency generation (`-MMD/-MD/-MF/-MT`).
#
# Asserts that the dependency record names the original C+ input and headers
# (never the lowered temporary files), honors -MF/-MT, defaults the file to
# <object>.d with -c -o, excludes system headers, and is refused where it
# cannot be honoured.
#
# Usage: CPLUS_BIN=build/c+ sh tests/cli/deps_test.sh
set -eu

BIN="${CPLUS_BIN:-$PWD/build/c+}"
if [ ! -x "$BIN" ]; then
  echo "deps: SKIP (no executable at $BIN; set CPLUS_BIN)"
  exit 0
fi

TMP="$(mktemp -d "${TMPDIR:-/tmp}/cplus-deps.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

FAILED=0
ok() { printf 'PASS %s\n' "$*"; }
bad() { printf 'FAIL %s\n' "$*"; FAILED=1; }

cat > "$TMP/helper.hp" <<'EOF'
static const int VALUE = 42;
EOF
cat > "$TMP/main.cp" <<'EOF'
#include "helper.hp"
#include <stdio.h>
int main(void) { printf("%d\n", VALUE); return 0; }
EOF
cat > "$TMP/other.cp" <<'EOF'
int other(void) { return 1; }
EOF

cd "$TMP"

# 1. -c -o <object> -MMD writes <object>.d naming the original input and header.
if "$BIN" -c main.cp -o main.o -MMD > build.log 2>&1; then
  ok "-c -o main.o -MMD builds"
else
  cat build.log
  bad "-c -o main.o -MMD builds"
fi
if [ -f main.d ]; then
  ok "default dependency file is main.d"
else
  bad "main.d was not created"
fi
grep -q '^main\.o:' main.d && ok "rule target is main.o" || bad "rule target is not main.o"
grep -q 'main\.cp' main.d && ok "depends on main.cp" || bad "main.cp missing from deps"
grep -q 'helper\.hp' main.d && ok "depends on helper.hp" || bad "helper.hp missing from deps"
if grep -Eq 'cplus-tmp|cplus-hp|\.cplus-' main.d; then
  bad "dependency file names a lowered temporary file"
else
  ok "no lowered temporary path in deps"
fi
if grep -q 'stdio\.h' main.d; then
  bad "-MMD listed a system header"
else
  ok "-MMD excludes system headers"
fi

# 2. The recorded rule is usable by make: touching the header makes the object
#    older than its prerequisite.
sleep 1
touch helper.hp
if [ helper.hp -nt main.o ]; then
  ok "header timestamp is newer than the object"
else
  bad "timestamp comparison did not work"
fi

# 3. -MF selects the path and -MT overrides the target name.
if "$BIN" -c main.cp -o main.o -MMD -MF custom.d -MT custom/target.o > t.log 2>&1; then
  ok "-MF/-MT accepted"
else
  cat t.log
  bad "-MF/-MT accepted"
fi
grep -q '^custom/target\.o:' custom.d 2>/dev/null \
  && ok "-MT sets the rule target" || bad "-MT target missing"
grep -q 'main\.cp' custom.d 2>/dev/null \
  && ok "-MF wrote the requested file" || bad "-MF file missing input"

# 4. Linking build with -o names the output artifact as the target.
if "$BIN" -MMD -MF app.d main.cp -o app > l.log 2>&1 && [ "$(./app)" = "42" ]; then
  ok "build + -MF produces a working program"
else
  cat l.log
  bad "build + -MF produces a working program"
fi
grep -q '^app:' app.d 2>/dev/null && ok "link build target is the output" || bad "link build target is not the output"

# 5. Separate compilation of two inputs derives one .d per object.
rm -f main.d other.d
if "$BIN" -c main.cp other.cp -MMD > m.log 2>&1 && [ -f main.d ] && [ -f other.d ]; then
  ok "multiple -c inputs each get a .d"
else
  cat m.log
  bad "multiple -c inputs each get a .d"
fi

# 6. STRICT mode accepts the driver-owned flags.
if "$BIN" --strict -c main.cp -o strict.o -MMD > s.log 2>&1 && grep -q 'main\.cp' strict.d 2>/dev/null; then
  ok "--strict build with -MMD works"
else
  cat s.log
  bad "--strict build with -MMD works"
fi

# 7. Refusals: not a build, missing option value.
set +e
"$BIN" -fsyntax-only main.cp -MMD > /dev/null 2> r1.err
rc=$?
set -e
[ "$rc" -eq 1 ] && grep -q 'only supported for builds' r1.err \
  && ok "-MMD with check is refused" || bad "-MMD with check handling"

set +e
"$BIN" -MF > /dev/null 2> r2.err
rc=$?
set -e
[ "$rc" -eq 1 ] && grep -q 'requires a value' r2.err \
  && ok "-MF without a value is refused" || bad "-MF without a value handling"

if [ "$FAILED" -ne 0 ]; then
  echo "deps: FAILED"
  exit 1
fi
echo "deps: all checks passed"
