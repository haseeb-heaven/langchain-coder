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

# 6. Plain C macro named internal must keep its static linkage.
if "$CPLUS" --no-sanitize -c "$ROOT/tests/visibility/cases/plain_c_macro.c" -o "$OUT/plain_c_macro.o" >"$OUT/plain_c_macro.log" 2>&1 &&
   "$CPLUS" --no-sanitize "$ROOT/tests/visibility/cases/plain_c_macro.c" -o "$OUT/plain_c_macro" >>"$OUT/plain_c_macro.log" 2>&1 &&
   "$OUT/plain_c_macro" &&
   [ "$(nm "$OUT/plain_c_macro.o" 2>/dev/null | awk '$3=="helper" || $3=="_macro_helper" || $3=="macro_helper" {print $2; exit}')" = "t" ]; then
  ok "plain_c_macro_internal_static_linkage"
else
  bad "plain_c_macro_internal_static_linkage" "see tests/visibility/out/plain_c_macro.log"
fi

# 7. Plain C typedef names named private/internal remain types.
if "$CPLUS" "$ROOT/tests/visibility/cases/plain_c_typedef.c" -o "$OUT/plain_c_typedef" >"$OUT/plain_c_typedef.log" 2>&1 &&
   "$OUT/plain_c_typedef"; then
  ok "plain_c_typedef_names"
else
  bad "plain_c_typedef_names" "see tests/visibility/out/plain_c_typedef.log"
fi

# 8. The same macro/typedef exclusions hold inside a C+ source file.
if "$CPLUS" "$ROOT/tests/visibility/cases/cplus_shadowed_specifiers.cp" -o "$OUT/cplus_shadowed" >"$OUT/cplus_shadowed.log" 2>&1 &&
   "$OUT/cplus_shadowed"; then
  ok "cplus_macro_and_typedef_exclusions"
else
  bad "cplus_macro_and_typedef_exclusions" "see tests/visibility/out/cplus_shadowed.log"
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

# 6b. Internal call from the declaring directory still resolves when the caller
#     is passed to the compiler as an absolute path.
if "$CPLUS" --strict --sanitize=none "$ROOT/tests/visibility/include/abs_caller.cp" \
     -o "$OUT/abs_caller" >"$OUT/abs_caller.log" 2>&1 &&
   "$OUT/abs_caller"; then
  ok "internal_same_directory_absolute_path"
else
  bad "internal_same_directory_absolute_path" "see tests/visibility/out/abs_caller.log"
fi

# 7. Cross-TU negative: app TU calling an internal declaration from another directory.
"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_internal.cp" >"$OUT/cross_internal.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_internal' is internal" "$OUT/cross_internal.log"; then
  ok "cross_tu_reject_internal"
else
  bad "cross_tu_reject_internal" "expected exit 1; see tests/visibility/out/cross_internal.log"
fi

# 8. Negative: a caller-local macro wrapper does not bypass VIS-1.
"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_macro_private.cp" >"$OUT/macro_private.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_secret' is private" "$OUT/macro_private.log"; then
  ok "reject_private_call_via_macro"
else
  bad "reject_private_call_via_macro" "expected exit 1; see tests/visibility/out/macro_private.log"
fi

# 9. Negative: a caller-local macro wrapper does not bypass VIS-2.
"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_macro_internal.cp" >"$OUT/macro_internal.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_internal' is internal" "$OUT/macro_internal.log"; then
  ok "reject_internal_call_via_macro"
else
  bad "reject_internal_call_via_macro" "expected exit 1; see tests/visibility/out/macro_internal.log"
fi

# 10. Negative: a macro wrapper defined in a header is still a call site.
"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_macro_header_private.cp" >"$OUT/macro_header_private.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_secret' is private" "$OUT/macro_header_private.log"; then
  ok "reject_private_call_via_header_macro"
else
  bad "reject_private_call_via_header_macro" "expected exit 1; see tests/visibility/out/macro_header_private.log"
fi

# 11. Positive: macro wrappers around public functions stay accepted.
if "$CPLUS" --sanitize=none "$ROOT/tests/visibility/cross_tu/app/main_public_macro.cp" \
     "$ROOT/tests/visibility/cross_tu/provider/defs.cp" \
     -o "$OUT/public_macro" >"$OUT/public_macro.log" 2>&1 &&
   "$OUT/public_macro" >"$OUT/public_macro.stdout" 2>"$OUT/public_macro.stderr" &&
   [ "$(cat "$OUT/public_macro.stdout")" = "11" ]; then
  ok "allow_public_call_via_macro"
else
  bad "allow_public_call_via_macro" "see tests/visibility/out/public_macro.log"
fi

if "$CPLUS" --sanitize=none "$ROOT/tests/visibility/cross_tu/app/main_public_macro_header.cp" \
     "$ROOT/tests/visibility/cross_tu/provider/defs.cp" \
     -o "$OUT/public_macro_header" >"$OUT/public_macro_header.log" 2>&1 &&
   "$OUT/public_macro_header" >"$OUT/public_macro_header.stdout" 2>"$OUT/public_macro_header.stderr" &&
   [ "$(cat "$OUT/public_macro_header.stdout")" = "11" ]; then
  ok "allow_public_call_via_header_macro"
else
  bad "allow_public_call_via_header_macro" "see tests/visibility/out/public_macro_header.log"
fi

# 12. Negative: object-like aliases, parenthesized designators and
#     argument-forwarding macros do not bypass VIS-1.
"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_macro_alias_private.cp" >"$OUT/macro_alias_private.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_secret' is private" "$OUT/macro_alias_private.log"; then
  ok "reject_private_call_via_object_macro_alias"
else
  bad "reject_private_call_via_object_macro_alias" "expected exit 1; see tests/visibility/out/macro_alias_private.log"
fi

"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_macro_parens_private.cp" >"$OUT/macro_parens_private.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_secret' is private" "$OUT/macro_parens_private.log"; then
  ok "reject_private_call_via_parenthesized_macro"
else
  bad "reject_private_call_via_parenthesized_macro" "expected exit 1; see tests/visibility/out/macro_parens_private.log"
fi

"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_macro_forward_private.cp" >"$OUT/macro_forward_private.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_secret' is private" "$OUT/macro_forward_private.log"; then
  ok "reject_private_call_via_forwarding_macro"
else
  bad "reject_private_call_via_forwarding_macro" "expected exit 1; see tests/visibility/out/macro_forward_private.log"
fi

# 13. Negative: the same alias/forwarding bypasses do not beat VIS-2.
"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_macro_alias_internal.cp" >"$OUT/macro_alias_internal.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_internal' is internal" "$OUT/macro_alias_internal.log"; then
  ok "reject_internal_call_via_macro_alias"
else
  bad "reject_internal_call_via_macro_alias" "expected exit 1; see tests/visibility/out/macro_alias_internal.log"
fi

# 14. Negative: a header-defined object-like alias is still a call site.
"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_macro_header_alias_private.cp" >"$OUT/macro_header_alias_private.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_secret' is private" "$OUT/macro_header_alias_private.log"; then
  ok "reject_private_call_via_header_macro_alias"
else
  bad "reject_private_call_via_header_macro_alias" "expected exit 1; see tests/visibility/out/macro_header_alias_private.log"
fi

# 15. Positive: after a local #undef a header wrapper no longer restricts.
if "$CPLUS" --sanitize=none "$ROOT/tests/visibility/cross_tu/app/main_public_macro_undef.cp" \
     -o "$OUT/public_macro_undef" >"$OUT/public_macro_undef.log" 2>&1 &&
   "$OUT/public_macro_undef" >"$OUT/public_macro_undef.stdout" 2>"$OUT/public_macro_undef.stderr" &&
   [ "$(cat "$OUT/public_macro_undef.stdout")" = "11" ]; then
  ok "allow_local_code_after_header_macro_undef"
else
  bad "allow_local_code_after_header_macro_undef" "see tests/visibility/out/public_macro_undef.log"
fi

# 16. Negative: variadic and token-pasting macro wrappers do not bypass VIS-1.
"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_macro_variadic_private.cp" >"$OUT/macro_variadic_private.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_secret' is private" "$OUT/macro_variadic_private.log"; then
  ok "reject_private_call_via_variadic_macro"
else
  bad "reject_private_call_via_variadic_macro" "expected exit 1; see tests/visibility/out/macro_variadic_private.log"
fi

"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_macro_paste_private.cp" >"$OUT/macro_paste_private.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_secret' is private" "$OUT/macro_paste_private.log"; then
  ok "reject_private_call_via_token_pasting_macro"
else
  bad "reject_private_call_via_token_pasting_macro" "expected exit 1; see tests/visibility/out/macro_paste_private.log"
fi

"$CPLUS" -fsyntax-only "$ROOT/tests/visibility/cross_tu/app/main_fail_macro_object_paste_private.cp" >"$OUT/macro_object_paste_private.log" 2>&1
rc=$?
if [ "$rc" -eq 1 ] && grep -qF "[CPLUS-VISIBILITY] function 'provider_secret' is private" "$OUT/macro_object_paste_private.log" &&
   grep -qF "(expanded from macro 'SEC')" "$OUT/macro_object_paste_private.log"; then
  ok "reject_private_call_via_object_paste_macro"
else
  bad "reject_private_call_via_object_paste_macro" "expected exit 1; see tests/visibility/out/macro_object_paste_private.log"
fi

# 17. Positive: variadic and token-pasting wrappers around a public function
#     stay accepted.
if "$CPLUS" --sanitize=none "$ROOT/tests/visibility/cross_tu/app/main_public_macro_variadic_paste.cp" \
     "$ROOT/tests/visibility/cross_tu/provider/defs.cp" \
     -o "$OUT/public_macro_variadic_paste" >"$OUT/public_macro_variadic_paste.log" 2>&1 &&
   "$OUT/public_macro_variadic_paste" >"$OUT/public_macro_variadic_paste.stdout" 2>"$OUT/public_macro_variadic_paste.stderr" &&
   [ "$(cat "$OUT/public_macro_variadic_paste.stdout")" = "11" ]; then
  ok "allow_public_call_via_variadic_and_paste_macro"
else
  bad "allow_public_call_via_variadic_and_paste_macro" "see tests/visibility/out/public_macro_variadic_paste.log"
fi

echo "visibility tests: $PASS passed, $FAIL failed"
if [ "$FAIL" -ne 0 ]; then
  printf '%b\n' "$failed"
  exit 1
fi
exit 0
