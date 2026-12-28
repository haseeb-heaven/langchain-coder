#!/usr/bin/env bash
# Single ABI-preservation gate. Every suite must pass; no suppression, no skips.
# Invariant: ordinary C pointers, layouts, calling conventions and exported
# application symbols are unchanged by c+ in LEGACY/DEFAULT/STRICT. The only
# permitted additions are documented cplus_* runtime exports.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
export CPLUS_BIN="${CPLUS_BIN:-$ROOT/build/c+}"
OUT="$ROOT/tests/compiler/abi_gate/results"
mkdir -p "$OUT"

status=0
run_suite() {
  name="$1"
  shift
  echo "=== ABI gate: $name ==="
  if "$@" > "$OUT/$name.log" 2>&1; then
    tail -2 "$OUT/$name.log" | sed 's/^/  /'
    echo "  PASS $name"
  else
    rc=$?
    echo "  FAIL $name (rc=$rc)"
    tail -25 "$OUT/$name.log" | sed 's/^/  /'
    if [ "$name" = precompiled ]; then
      for lab_log in results.log lib_build.log app_build.log rebuild.log; do
        lab_path="$ROOT/build/abi-precompiled/$lab_log"
        if [ -f "$lab_path" ]; then
          echo "  --- $lab_path ---"
          sed 's/^/  /' "$lab_path"
        fi
      done
    fi
    status=1
  fi
}

run_suite abi_safety python3 "$ROOT/tests/compiler/abi_safety/run_suite.py"
run_suite abi_mixed python3 "$ROOT/tests/compiler/abi_mixed/run_suite.py"
run_suite abi_real_world python3 "$ROOT/tests/compiler/abi_real_world/run_suite.py"
run_suite codegen_cross_tu sh "$ROOT/tests/abi/codegen_cross_tu/run.sh"
run_suite cross_compiler python3 "$ROOT/tests/compiler/cross_compiler/run_suite.py"
run_suite source_preservation python3 "$ROOT/tests/compiler/source_preservation/run.py"
# Issues #186/#187: host-struct purity, header hygiene, every stdlib/*.hp
# boundary, precompiled C <-> C+ linking in both directions, and the safe-s
# catalog/doc sync. None of these suites is optional; any failure fails the
# whole gate. See docs/abi/ABI_GATE.md and docs/abi/STRICT_C_ABI_BOUNDARY.md.
run_suite host_abi_purity python3 "$ROOT/tests/abi/host_abi_purity/run.py"
run_suite c_to_cp sh "$ROOT/tests/abi/c_to_cp/run.sh"
run_suite precompiled sh "$ROOT/tests/abi/precompiled/run_precompiled_lab.sh"
run_suite hp_boundary python3 "$ROOT/tests/compiler/abi_gate/run_hp_boundary.py"
run_suite safe_s_catalog python3 "$ROOT/tests/compiler/abi_gate/check_safe_s_catalog.py"
# Issue #252: additive C/C++/C+ interoperability regressions.  The lab runs
# first; the second suite verifies its transcript enforces all four properties
# (struct/calling-convention parity, mixed translation units, exported symbols,
# safe FFI boundary rejection) with no skipped or failed checks.
run_suite issue252_interop sh "$ROOT/tests/abi/issue252_interop/run.sh"
run_suite issue252_interop_gate python3 "$ROOT/tests/compiler/abi_gate/check_issue252_interop.py"

if [ "$status" -ne 0 ]; then
  echo "ABI preservation gate: FAIL"
  exit 1
fi
echo "ABI preservation gate: PASS (13 suites)"
