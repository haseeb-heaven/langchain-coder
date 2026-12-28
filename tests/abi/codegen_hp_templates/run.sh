#!/usr/bin/env bash
# Regression suite for #857, #858, #859: templates and out-of-line member
# definitions declared in `.hp` headers, and template deduction from a method
# call expression.  Runs in LEGACY, DEFAULT and STRICT modes.
set -u

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
CPLUS_BIN="${CPLUS_BIN:-$ROOT/build/c+}"
SUITE="$ROOT/tests/abi/codegen_hp_templates"
if [[ ! -x "$CPLUS_BIN" ]]; then
  echo "error: C+ compiler not found at $CPLUS_BIN" >&2
  exit 1
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

PASS=0
FAIL=0
fail() {
  FAIL=$((FAIL + 1))
  echo "FAIL: $1"
}
pass() {
  PASS=$((PASS + 1))
  echo "PASS: $1"
}

for mode in --legacy-c --default --strict; do
  label="${mode#--}"

  # #857: class and function templates declared in a `.hp` header.
  if "$CPLUS_BIN" "$mode" --sanitize=none "$SUITE/main857.cp" -o "$TMP/t857_$label" \
      >"$TMP/t857_$label.log" 2>&1; then
    out="$("$TMP/t857_$label")"
    if [[ "$out" == "8 16" ]]; then
      pass "#857 $label header templates"
    else
      fail "#857 $label output was '$out', expected '8 16'"
    fi
  else
    fail "#857 $label compilation failed: $(tail -3 "$TMP/t857_$label.log")"
  fi

  # #858: out-of-line definitions for a class declared in a `.hp` header.
  if "$CPLUS_BIN" "$mode" --sanitize=none "$SUITE/impl858.cp" "$SUITE/main858.cp" \
      -o "$TMP/t858_$label" >"$TMP/t858_$label.log" 2>&1; then
    out="$("$TMP/t858_$label")"
    if [[ "$out" == "40" ]]; then
      pass "#858 $label out-of-line methods from .hp"
    else
      fail "#858 $label output was '$out', expected '40'"
    fi
  else
    fail "#858 $label compilation failed: $(tail -3 "$TMP/t858_$label.log")"
  fi

  # #859: deduction from a method call must diagnose, never emit invalid C
  # that blames the backend for an undeclared template instantiation.
  if "$CPLUS_BIN" "$mode" --sanitize=none "$SUITE/tdeduce859.cp" \
      -o "$TMP/t859_$label" >"$TMP/t859_$label.log" 2>&1; then
    fail "#859 $label compiled instead of diagnosing failed deduction"
  elif grep -q "cannot deduce template parameter 'T' of 'twice'" \
      "$TMP/t859_$label.log"; then
    pass "#859 $label method-call deduction diagnostic"
  else
    fail "#859 $label missing clear deduction diagnostic: $(tail -3 "$TMP/t859_$label.log")"
  fi

  # #859: arithmetic operands keep deducing their leading operand's type.
  if "$CPLUS_BIN" "$mode" --sanitize=none "$SUITE/arith859.cp" \
      -o "$TMP/t859a_$label" >"$TMP/t859a_$label.log" 2>&1; then
    out="$("$TMP/t859a_$label")"
    if [[ "$out" == "6 8 16 6" ]]; then
      pass "#859 $label arithmetic operand deduction"
    else
      fail "#859 $label arithmetic output was '$out', expected '6 8 16 6'"
    fi
  else
    fail "#859 $label arithmetic deduction failed: $(tail -3 "$TMP/t859a_$label.log")"
  fi
done

echo "codegen_hp_templates: $PASS passed, $FAIL failed"
[[ "$FAIL" -eq 0 ]]
