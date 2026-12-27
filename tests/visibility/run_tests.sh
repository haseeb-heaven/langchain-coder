#!/bin/sh
# Function-visibility tests: positive execution, call-site rejection and
# cross-translation-unit enforcement.  Usage: tests/visibility/run_tests.sh
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
OUT="$ROOT/tests/visibility/out"
rm -rf "$OUT"
mkdir -p "$OUT"
PASS=0
FAIL=0
failed=""

ok() { PASS=$((PASS + 1)); printf '  ok   %s\n' "$1"; }
bad() { FAIL=$((FAIL + 1)); failed="$failed\n  - $1: $2"; printf '  FAIL %s (%s)\n' "$1" "$2"; }

if [ ! -x "$CPLUS" ]; then
  echo "error: C+ compiler not found at $CPLUS" >&2
  exit 2
fi

# 1. Positive: public entry points call private/internal helpers internally.
if "$CPLUS" "$ROOT/tests/visibility/cases/positive.cp" -o "$OUT/positive" >"$OUT/positive.log" 2>&1 &&
   "$OUT/positive" >"$OUT/positive.stdout" 2>"$OUT/positive.stderr" &&
   [ "$(cat "$OUT/positive.stdout")" = "12 104 1004" ]; then
  ok "positive_public_wrappers"
else
  bad "positive_public_wrappers" "see tests/visibility/out/positive.log"
fi

# 2. Negative: direct call to a private header function is rejected.
"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cases/negative_private.cp" >"$OUT/negative_private.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'mod_private' is private" "$OUT/negative_private.log" &&
   grep -qF "declared 'private' at" "$OUT/negative_private.log" &&
   grep -qF "negative_private.cp:4" "$OUT/negative_private.log"; then
  ok "reject_private_call"
else
  bad "reject_private_call" "expected exit 1 with [CPLUS-VISIBILITY]; see tests/visibility/out/negative_private.log"
fi

# 3. Negative: call to an internal function from another directory is rejected.
"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cases/negative_internal.cp" >"$OUT/negative_internal.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'mod_internal' is internal" "$OUT/negative_internal.log" &&
   grep -qF "same directory" "$OUT/negative_internal.log" 2>/dev/null; then
  ok "reject_internal_cross_directory"
elif [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'mod_internal' is internal" "$OUT/negative_internal.log" &&
     grep -qF "declared 'internal' at" "$OUT/negative_internal.log"; then
  ok "reject_internal_cross_directory"
else
  bad "reject_internal_cross_directory" "expected exit 1 with [CPLUS-VISIBILITY]; see tests/visibility/out/negative_internal.log"
fi

# 4. ABI/layout: the stripped specifier leaves sizes and function types intact.
if "$CPLUS" "$ROOT/tests/visibility/cases/abi_layout.cp" -o "$OUT/abi_layout" >"$OUT/abi.log" 2>&1 &&
   "$OUT/abi_layout"; then
  ok "abi_and_layout_unchanged"
else
  bad "abi_and_layout_unchanged" "see tests/visibility/out/abi.log"
fi

# 5. Plain C compatibility: private/internal remain ordinary identifiers.
if "$CPLUS" "$ROOT/tests/visibility/cases/legacy_identifier.c" -o "$OUT/legacy_identifier" >"$OUT/legacy.log" 2>&1 &&
   "$OUT/legacy_identifier"; then
  ok "plain_c_identifiers"
else
  bad "plain_c_identifiers" "see tests/visibility/out/legacy.log"
fi

# 5. Cross-TU positive: provider and app compile as separate objects and link.
if "$CPLUS" --no-sanitize -c "$ROOT/tests/visibility/cross_tu/provider/defs.cp" -o "$OUT/defs.o" >"$OUT/defs.log" 2>&1 &&
   "$CPLUS" --no-sanitize -c "$ROOT/tests/visibility/cross_tu/provider/same_dir.cp" -o "$OUT/same_dir.o" >>"$OUT/defs.log" 2>&1 &&
   "$CPLUS" --no-sanitize -c "$ROOT/tests/visibility/cross_tu/app/main.cp" -o "$OUT/main.o" >"$OUT/main.log" 2>&1 &&
   ${CC:-cc} "$OUT/defs.o" "$OUT/same_dir.o" "$OUT/main.o" "$ROOT/build/libcplus_runtime.a" -o "$OUT/cross_tu" >"$OUT/link.log" 2>&1 &&
   "$OUT/cross_tu" >"$OUT/cross_tu.stdout" 2>"$OUT/cross_tu.stderr" &&
   [ "$(cat "$OUT/cross_tu.stdout")" = "9 2" ]; then
  ok "cross_tu_public_link_and_run"
else
  bad "cross_tu_public_link_and_run" "see tests/visibility/out/defs.log main.log link.log"
fi

# 6. Cross-TU negative: app TU calling a private declaration from a header.
"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_private.cp" >"$OUT/cross_private.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_secret' is private" "$OUT/cross_private.log"; then
  ok "cross_tu_reject_private"
else
  bad "cross_tu_reject_private" "expected exit 1; see tests/visibility/out/cross_private.log"
fi

# 7. Cross-TU negative: app TU calling an internal declaration from another directory.
"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_internal.cp" >"$OUT/cross_internal.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_internal' is internal" "$OUT/cross_internal.log"; then
  ok "cross_tu_reject_internal"
else
  bad "cross_tu_reject_internal" "expected exit 1; see tests/visibility/out/cross_internal.log"
fi

echo "visibility tests: $PASS passed, $FAIL failed"
if [ "$FAIL" -ne 0 ]; then
  printf '%b\n' "$failed"
  exit 1
fi
exit 0
