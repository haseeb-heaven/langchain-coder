#!/usr/bin/env python3
"""Minimal positive/negative reproducer audit for eight safety areas.

Expectations are pinned to develop HEAD 28d26109. A mismatch means the
guarantee level moved and the limitation docs must be updated with it.
Run: CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/safety_audit_reproducers/run_audit.py
"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))
OUT = os.path.join(HERE, "results")
os.makedirs(OUT, exist_ok=True)

# (name, argv, want_rc, required substring, area classification)
CHECKS = [
    ("provenance_ok", None, 0, "7\n", "FIXED"),
    ("temporal_uaf_neg", ["check", "temporal_uaf_neg.cp"], 1, "released", "FIXED"),
    ("escape_dynamic_ok", None, 0, "20\n", "FIXED"),
    ("escape_dynamic_neg", ["check", "--strict", "escape_dynamic_neg.cp"], 1, "address of local escapes through out-parameter", "FIXED"),
    ("escape_struct_slot_neg", ["check", "--strict", "escape_struct_slot_neg.cp"], 1, "address of local escapes through out-parameter", "FIXED"),
    ("escape_ptr_copy_neg", ["check", "--strict", "escape_ptr_copy_neg.cp"], 1, "address of local escapes through out-parameter", "FIXED"),
    ("escape_ptr_arith_neg", ["check", "--strict", "escape_ptr_arith_neg.cp"], 1, "address of local escapes through out-parameter", "FIXED"),
    ("escape_helper_neg", ["check", "--strict", "escape_helper_neg.cp"], 1, "address of local escapes through out-parameter", "FIXED"),
    ("escape_helper_chain_neg", ["check", "--strict", "escape_helper_chain_neg.cp"], 1, "address of local escapes through out-parameter", "FIXED"),
    ("alias_disjoint_ok", None, 0, "1 2\n", "FIXED"),
    ("alias_same_call_neg", ["check", "--strict", "alias_same_call_neg.cp"], 1, "exclusive mutable borrow violated", "FIXED"),
    ("alias_readwrite_neg", ["check", "--strict", "alias_readwrite_neg.cp"], 1, "exclusive mutable borrow violated", "FIXED"),
    ("alias_struct_member_neg", ["check", "--strict", "alias_struct_member_neg.cp"], 1, "exclusive mutable borrow violated", "FIXED"),
    ("alias_array_elem_neg", ["check", "--strict", "alias_array_elem_neg.cp"], 1, "exclusive mutable borrow violated", "FIXED"),
    ("alias_ptr_arith_neg", ["check", "--strict", "alias_ptr_arith_neg.cp"], 1, "exclusive mutable borrow violated", "FIXED"),
    ("alias_cast_neg", ["check", "--strict", "alias_cast_neg.cp"], 1, "exclusive mutable borrow violated", "FIXED"),
    ("alias_helper_neg", ["check", "--strict", "alias_helper_neg.cp"], 1, "exclusive mutable borrow violated", "FIXED"),
    ("alias_helper_chain_neg", ["check", "--strict", "alias_helper_chain_neg.cp"], 1, "exclusive mutable borrow violated", "FIXED"),
    ("alias_global_ptr_neg", ["check", "--strict", "alias_global_ptr_neg.cp"], 1, "exclusive mutable borrow violated", "FIXED"),
    ("alias_struct_distinct_ok", ["check", "--strict", "alias_struct_distinct_ok.cp"], 0, "ok", "FIXED"),
    ("cross_statement_alias_neg", ["check", "--strict", "cross_statement_alias_neg.cp"], 1, "exclusive mutable borrow violated", "FIXED"),
    ("cross_statement_same_ok", ["check", "--strict", "cross_statement_same_ok.cp"], 0, "ok", "FIXED"),
    ("leak_ok", None, 0, "1\n", "FIXED"),
    ("leak_early_neg", ["check", "--strict", "leak_early_neg.cp"], 1, "possible memory leak", "FIXED"),
    ("leak_switch_neg", ["check", "--strict", "leak_switch_neg.cp"], 1, "possible memory leak", "FIXED"),
    ("leak_goto_neg", ["check", "--strict", "leak_goto_neg.cp"], 1, "possible memory leak", "FIXED"),
    ("xtu_ok", None, 0, "42\n", "FIXED"),
    ("xtu_stale_neg", ["check", "xtu_stale_neg_main.cp", "xtu_ok_helper.cp"], 1, "use-after-free", "FIXED"),
    ("ffi_unresolved_default", ["check", "ffi_unresolved_neg.cp"], 0, "ok", "PARTIAL"),
    ("ffi_unresolved_strict", ["check", "--strict", "ffi_unresolved_neg.cp"], 1, "[CPLUS-FFI]", "FAIL-CLOSED"),
    ("xtu_write_strict", ["check", "--strict", "xtu_write_main.cp", "xtu_write_helper.cp"], 1, "cross-TU call to 'write_through'", "FAIL-CLOSED"),
    ("xtu_write_build_strict", ["--strict", "--sanitize=none", "xtu_write_main.cp", "xtu_write_helper.cp", "-o", "results/xtu_write_strict.bin"], 1, "cross-TU call to 'write_through'", "FAIL-CLOSED"),
    ("xtu_write_same_tu_ok", ["check", "--strict", "xtu_write_same_tu_ok.cp"], 0, "ok", "FIXED"),
    ("race_ok", None, 0, "2000\n", "PARTIAL"),
    ("race_neg", ["check", "--strict", "race_neg.cp"], 1, "unsynchronized write to shared global 'g'", "FIXED"),
    ("race_byvalue_ok_default", ["check", "race_byvalue_ok.cp"], 0, "ok", "FIXED"),
    ("race_byvalue_ok_strict", ["check", "--strict", "race_byvalue_ok.cp"], 0, "ok", "FIXED"),
    ("race_param_write_ok_default", ["check", "race_param_write_ok.cp"], 0, "ok", "FIXED"),
    ("race_param_write_ok_strict", ["check", "--strict", "race_param_write_ok.cp"], 0, "ok", "FIXED"),
    ("leak_global_transfer_ok", ["check", "--strict", "leak_global_transfer_ok.cp"], 0, "ok", "FIXED"),
    ("leak_array_transfer_ok", ["check", "--strict", "leak_array_transfer_ok.cp"], 0, "ok", "FIXED"),
    ("exception_ok", None, 0, "D1 caught\n", "FIXED"),
    ("exception_ok_strict", ["check", "--strict", "exception_ok.cp"], 0, "ok", "FIXED"),
    ("exception_neg", ["check", "exception_neg.cp"], 1, "bypasses C+ cleanup", "FIXED"),
    ("exception_neg_strict", ["check", "--strict", "exception_neg.cp"], 1, "bypasses C+ cleanup", "FIXED"),
    ("stdlib_double_drop_ok", ["check", "stdlib_double_drop_ok.cp"], 0, "ok", "FIXED"),
    ("stdlib_double_drop_strict_ok", ["check", "--strict", "stdlib_double_drop_ok.cp"], 0, "ok", "FIXED"),
    ("user_double_drop_neg", ["check", "--strict", "user_double_drop_neg.cp"], 1, "explicitly dropped more than once", "FIXED"),
    ("strmap_null_ok", ["check", "--strict", "strmap_null_ok.cp"], 0, "ok", "FIXED"),
    ("null_guard_neg", ["check", "--strict", "null_guard_neg.cp"], 1, "null pointer argument", "FIXED"),
]


def cplus(args):
    p = subprocess.run([BIN] + args, cwd=HERE, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, text=True, timeout=180)
    return p.returncode, p.stdout + p.stderr


SRC_OVERRIDE = {"xtu_ok": ["xtu_ok_main.cp", "xtu_ok_helper.cp"]}


def build_run(name):
    exe = os.path.join(OUT, name + ".bin")
    rc, out = cplus(SRC_OVERRIDE.get(name, [name + ".cp"]) + ["-o", exe])
    if rc != 0:
        return rc, out
    p = subprocess.run([exe], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       text=True, timeout=30)
    return p.returncode, p.stdout + p.stderr


failed = 0
for name, argv, want_rc, want, level in CHECKS:
    if argv is None:
        rc, out = build_run(name)
    else:
        rc, out = cplus(argv)
    ok = rc == want_rc and want in out
    failed += 0 if ok else 1
    shown = " ".join(out.split())[:140]
    print(("PASS " if ok else "FAIL ") + name + " [" + level + "] rc=%d %s" % (rc, shown))

wasm = os.path.join(HERE, "wasm_parity.mjs")
if os.path.exists(wasm):
    p = subprocess.run(["node", wasm], cwd=ROOT, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, text=True, timeout=300)
    out = p.stdout + p.stderr
    ok = ("uaf_parity=OK" in out and "bounds_parity=OK" in out
          and "dynamic_bounds_parity=OK" in out
          and "out_escape_parity=OK" in out
          and "dynamic_escape_parity=OK" in out
          and "escape_ok_parity=OK" in out
          and "alias_parity=OK" in out
          and "alias_rw_parity=OK" in out
          and "return_local_parity=OK" in out
          and "thread_fail_closed_parity=OK" in out)
    failed += 0 if ok else 1
    print(("PASS " if ok else "FAIL ") + "browser_wasm_parity [PARTIAL] "
          + " ".join(out.split())[:200])

print("\n%d passed / %d failed" % (len(CHECKS) + 1 - failed, failed))
sys.exit(1 if failed else 0)
