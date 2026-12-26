#!/usr/bin/env python3
"""Ownership/lifetime residual audit suite (issue #407, parent #289).

Each case is a minimal positive or negative reproducer for one of the four
documented residual gaps, run in DEFAULT, STRICT and (where it applies) LEGACY
mode. The suite asserts the exact guarantee level observed on develop:

  FIXED            unsafe input is rejected (or the safe input accepted)
  FAIL-CLOSED      STRICT rejects an operation it cannot verify
  UNSUPPORTED      documented limitation; the suite pins current behaviour so
                   a future change is noticed instead of silently drifting

Run: CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/ownership_lifetime/run_suite.py
"""
import json
import os
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))
HERE = os.path.dirname(os.path.abspath(__file__))
CASES = os.path.join(HERE, "cases")
OUT = os.path.join(HERE, "results")


def run(args, cwd=None, timeout=90):
    p = subprocess.run(
        [BIN] + args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, timeout=timeout, cwd=cwd,
    )
    return p.returncode, p.stdout, p.stderr


def main():
    os.makedirs(OUT, exist_ok=True)
    records = []

    def check_case(name, args, want_rc, want_diags=(), want_out=None,
                   forbid_diags=(), classification="FIXED"):
        rc, out, err = run(args)
        combined = out + err
        ok = rc == want_rc
        missing = [d for d in want_diags if d not in combined]
        present = [d for d in forbid_diags if d in combined]
        if missing or present or want_out is not None and want_out not in out:
            ok = False
        detail = "rc=%d want=%d" % (rc, want_rc)
        if missing:
            detail += " missing_diag=%r" % (missing,)
        if present:
            detail += " unexpected_diag=%r" % (present,)
        if want_out is not None and want_out not in out:
            detail += " missing_out=%r" % (want_out,)
        if not ok:
            detail += " | output: " + " ".join(combined.split())[:300]
        records.append({"name": name, "passed": ok,
                        "classification": classification, "detail": detail})
        print(("PASS " if ok else "FAIL ") + name + " [" + classification +
              "]: " + detail)

    def build_and_run(name, srcs, want_stdout, classification="FIXED"):
        exe = os.path.join(OUT, name + ".bin")
        rc, out, err = run(["--no-werror"] + srcs + ["-o", exe, "-I", CASES])
        if rc != 0:
            records.append({"name": name, "passed": False,
                            "classification": classification,
                            "detail": "build rc=%d: %s" % (rc, (out + err)[:300])})
            print("FAIL " + name + " [" + classification + "]: build rc=%d" % rc)
            return
        p = subprocess.run([exe], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           text=True, timeout=30)
        ok = p.returncode == 0 and p.stdout == want_stdout
        detail = "run rc=%d stdout=%r want=%r" % (p.returncode, p.stdout, want_stdout)
        records.append({"name": name, "passed": ok,
                        "classification": classification, "detail": detail})
        print(("PASS " if ok else "FAIL ") + name + " [" + classification +
              "]: " + detail)

    def c(*names):
        return [os.path.join(CASES, n) for n in names]

    # --- Gap 1: stale cross-TU handle after allocator address reuse ----------
    check_case("reuse_default_silent", ["check"] + c("reuse_main.cp", "reuse_holder.cp"),
               0, ["provenance UNKNOWN"], classification="UNSUPPORTED")
    check_case("reuse_strict_check",
               ["check", "--strict"] + c("reuse_main.cp", "reuse_holder.cp"),
               1, ["[CPLUS-FFI]", "release of pointer 'stale'"],
               classification="FAIL-CLOSED")
    check_case("reuse_strict_build",
               ["--strict"] + c("reuse_main.cp", "reuse_holder.cp") +
               ["-o", os.path.join(OUT, "reuse_strict.bin")],
               1, ["release of pointer 'stale'"], classification="FAIL-CLOSED")
    check_case("reuse_legacy_disabled",
               ["--legacy-c", "-fsyntax-only"] + c("reuse_main.cp", "reuse_holder.cp"),
               0, classification="UNSUPPORTED")

    # --- Gap 2: borrow/exclusivity and typed lifetime ------------------------
    check_case("excl_addr_default", ["check"] + c("excl_addr.cp"), 1,
               ["exclusive mutable borrow violated"])
    check_case("excl_addr_strict", ["check", "--strict"] + c("excl_addr.cp"), 1,
               ["exclusive mutable borrow violated"])
    check_case("excl_ptr_strict", ["check", "--strict"] + c("excl_ptr.cp"), 1,
               ["exclusive mutable borrow violated"])
    check_case("excl_distinct_strict", ["check", "--strict"] + c("excl_distinct.cp"), 0)
    check_case("excl_readwrite_rejected_strict",
               ["check", "--strict"] + c("excl_readwrite.cp"), 1,
               ["exclusive mutable borrow violated"])
    check_case("escape_out_field_default", ["check"] + c("escape_out_field.cp"), 1,
               ["address of local escapes through out-parameter"])
    check_case("escape_out_field_strict", ["check", "--strict"] + c("escape_out_field.cp"),
               1, ["address of local escapes through out-parameter"])
    check_case("escape_out_index_default", ["check"] + c("escape_out_index.cp"), 1,
               ["address of local escapes through out-parameter"])
    check_case("escape_out_index_strict",
               ["check", "--strict"] + c("escape_out_index.cp"), 1,
               ["address of local escapes through out-parameter"])
    check_case("escape_out_field_legacy",
               ["--legacy-c", "-fsyntax-only"] + c("escape_out_field.cp"), 0,
               classification="UNSUPPORTED")
    for case in ("escape_out_alias", "escape_out_cast", "escape_out_cond",
                 "escape_out_array_decay", "escape_out_field_addr",
                 "escape_out_local_copy"):
        check_case(case + "_default", ["check"] + c(case + ".cp"), 1,
                   ["address of local escapes through out-parameter"])
        check_case(case + "_strict",
                   ["check", "--strict"] + c(case + ".cp"), 1,
                   ["address of local escapes through out-parameter"])
    check_case("escape_out_struct_copy_default",
               ["check"] + c("escape_out_struct_copy.cp"), 1,
               ["struct holding the address of a local escapes"])
    check_case("escape_out_struct_copy_strict",
               ["check", "--strict"] + c("escape_out_struct_copy.cp"), 1,
               ["struct holding the address of a local escapes"])
    # Round 4 (#441): a frame-local address stored into a constant-index slot
    # of a frame-local array and read back into an out-parameter is the same
    # escape, no longer accepted.
    for case in ("escape_out_indirect_array",):
        check_case(case + "_default", ["check"] + c(case + ".cp"), 1,
                   ["address of local escapes through out-parameter"])
        check_case(case + "_strict",
                   ["check", "--strict"] + c(case + ".cp"), 1,
                   ["address of local escapes through out-parameter"])
    # Round 5: a dynamic index into a frame-local slot array may select an
    # element holding a frame-local address, so the escape is rejected too.
    for case in ("escape_out_dynamic_array",):
        check_case(case + "_default", ["check"] + c(case + ".cp"), 1,
                   ["address of local escapes through out-parameter"])
        check_case(case + "_strict",
                   ["check", "--strict"] + c(case + ".cp"), 1,
                   ["address of local escapes through out-parameter"])
    # Local-copy chain, integer round-trip and local struct/union field read
    # (round 3): the out-parameter escape check now resolves those sources.
    for case in ("escape_out_int_roundtrip", "escape_out_two_step",
                 "escape_out_field_read", "escape_out_union_field"):
        check_case(case + "_default", ["check"] + c(case + ".cp"), 1,
                   ["address of local escapes through out-parameter"])
        check_case(case + "_strict",
                   ["check", "--strict"] + c(case + ".cp"), 1,
                   ["address of local escapes through out-parameter"])
    # Conditional ownership leaks: the CFG walker models early returns,
    # loop break/continue, switch arms and goto/label edges.  DEFAULT keeps the
    # advisory note; STRICT rejects the possible leak.
    check_case("leak_possible_early_default",
               ["check"] + c("leak_possible_early.cp"), 0,
               ["possible memory leak"], classification="PARTIAL")
    check_case("leak_possible_early_strict",
               ["check", "--strict"] + c("leak_possible_early.cp"), 1,
               ["possible memory leak"])
    check_case("leak_possible_loop_strict",
               ["check", "--strict"] + c("leak_possible_loop.cp"), 1,
               ["possible memory leak"])
    check_case("leak_possible_break_strict",
               ["check", "--strict"] + c("leak_possible_break.cp"), 1,
               ["possible memory leak"])
    check_case("leak_possible_continue_strict",
               ["check", "--strict"] + c("leak_possible_continue.cp"), 1,
               ["possible memory leak"])
    check_case("leak_conditional_release_strict",
               ["check", "--strict"] + c("leak_conditional_release.cp"), 1,
               ["possible memory leak"])
    check_case("leak_loop_release_ok_strict",
               ["check", "--strict"] + c("leak_loop_release_ok.cp"), 0)
    check_case("leak_null_guard_ok_strict",
               ["check", "--strict"] + c("leak_null_guard_ok.cp"), 0)
    check_case("leak_field_transfer_ok_default",
               ["check"] + c("leak_field_transfer_ok.cp"), 0,
               forbid_diags=["memory leak"])
    check_case("leak_goto_skip_rejected",
               ["check", "--strict"] + c("leak_goto_skip.cp"), 1,
               ["bypasses C+ cleanup", "possible memory leak"])
    check_case("leak_switch_skip_rejected",
               ["check", "--strict"] + c("leak_switch_skip.cp"), 1,
               ["possible memory leak"])
    check_case("escape_out_ok_strict", ["check", "--strict"] + c("escape_out_ok.cp"), 0)
    build_and_run("escape_out_ok_run", c("escape_out_ok.cp"), "7\n")
    check_case("escape_global_strict", ["check", "--strict"] + c("escape_global.cp"),
               1, ["may still be stored in global"])
    check_case("managed_release_ok_strict",
               ["check", "--strict"] + c("managed_release_ok.cp"), 0)

    # --- Realloc supersession: old handle must not be used or released --------
    check_case("realloc_stale_default", ["check"] + c("realloc_stale.cp"), 1,
               ["superseded by realloc"])
    check_case("realloc_stale_strict",
               ["check", "--strict"] + c("realloc_stale.cp"), 1,
               ["superseded by realloc"])
    check_case("realloc_old_release_default", ["check"] + c("realloc_old_release.cp"),
               1, ["superseded by realloc"])
    check_case("realloc_old_release_strict",
               ["check", "--strict"] + c("realloc_old_release.cp"), 1,
               ["superseded by realloc"])
    check_case("realloc_checked_ok_strict",
               ["check", "--strict"] + c("realloc_checked_ok.cp"), 0)
    check_case("realloc_null_branch_ok_strict",
               ["check", "--strict"] + c("realloc_null_branch_ok.cp"), 0)
    check_case("realloc_read_stale_default",
               ["check"] + c("realloc_read_stale.cp"), 1,
               ["superseded by realloc"])
    check_case("realloc_read_stale_strict",
               ["check", "--strict"] + c("realloc_read_stale.cp"), 1,
               ["superseded by realloc"])
    check_case("realloc_fail_branch_read_ok_strict",
               ["check", "--strict"] + c("realloc_fail_branch_read_ok.cp"), 0)
    check_case("realloc_null_return_ok_strict",
               ["check", "--strict"] + c("realloc_null_return_ok.cp"), 0)

    # --- Gap 3: general temporal safety / use-after-free ---------------------
    check_case("uaf_same_tu_default", ["check"] + c("uaf_same_tu.cp"), 1,
               ["use-after-free"])
    check_case("uaf_same_tu_strict", ["check", "--strict"] + c("uaf_same_tu.cp"), 1,
               ["use-after-free"])
    check_case("uaf_int_roundtrip_default", ["check"] + c("uaf_int_roundtrip.cp"), 1,
               ["use-after-free"])
    check_case("uaf_int_roundtrip_strict",
               ["check", "--strict"] + c("uaf_int_roundtrip.cp"), 1,
               ["use-after-free"])
    check_case("uaf_union_default", ["check"] + c("uaf_union.cp"), 1,
               ["use-after-free"])
    check_case("uaf_union_strict", ["check", "--strict"] + c("uaf_union.cp"), 1,
               ["use-after-free"])

    # Loop-carried double release: the static pass checks one iteration and
    # the runtime guard traps the second release deterministically.
    loop_exe = os.path.join(OUT, "loop_double_free.bin")
    rc, out, err = run(["--no-werror"] + c("loop_double_free.cp") +
                       ["-o", loop_exe])
    if rc != 0:
        records.append({"name": "loop_double_free_runtime",
                        "passed": False, "classification": "RUNTIME-CHECKED",
                        "detail": "build rc=%d: %s" % (rc, (out + err)[:300])})
        print("FAIL loop_double_free_runtime [RUNTIME-CHECKED]: build rc=%d" % rc)
    else:
        p = subprocess.run([loop_exe], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, text=True, timeout=30)
        combined = (p.stdout or "") + (p.stderr or "")
        ok = p.returncode == 104 and "double free" in combined
        detail = "run rc=%d want=104 stderr=%r" % (p.returncode,
                                                   combined[:120])
        records.append({"name": "loop_double_free_runtime", "passed": ok,
                        "classification": "RUNTIME-CHECKED",
                        "detail": detail})
        print(("PASS " if ok else "FAIL ") +
              "loop_double_free_runtime [RUNTIME-CHECKED]: " + detail)

    # --- Gap 4: cross-TU ownership effects and unresolved external calls -----
    check_case("xtu_free_default", ["check"] + c("xtu_free_main.cp", "xtu_free_helper.cp"),
               1, ["use-after-free"])
    check_case("xtu_free_strict",
               ["check", "--strict"] + c("xtu_free_main.cp", "xtu_free_helper.cp"),
               1, ["[CPLUS-FFI]"])
    check_case("xtu_safe_strict_per_tu", ["check", "--strict"] + c("xtu_safe_main.cp", "xtu_safe_helper.cp"),
               1, ["[CPLUS-FFI]"], classification="FAIL-CLOSED")
    build_and_run("xtu_safe_run", c("xtu_safe_main.cp", "xtu_safe_helper.cp"), "42\n")
    check_case("unresolved_default_silent", ["check"] + c("unresolved_ext.cp"), 0,
               classification="UNSUPPORTED")
    check_case("unresolved_strict_fail_closed",
               ["check", "--strict"] + c("unresolved_ext.cp"), 1,
               ["[CPLUS-FFI]"], classification="FAIL-CLOSED")
    check_case("unresolved_varargs_default",
               ["check"] + c("unresolved_varargs.cp"), 0,
               classification="UNSUPPORTED")
    check_case("unresolved_varargs_strict_fail_closed",
               ["check", "--strict"] + c("unresolved_varargs.cp"), 1,
               ["[CPLUS-FFI]"], classification="FAIL-CLOSED")
    check_case("unresolved_callback_default",
               ["check"] + c("unresolved_callback.cp"), 0,
               classification="UNSUPPORTED")
    check_case("unresolved_callback_strict_fail_closed",
               ["check", "--strict"] + c("unresolved_callback.cp"), 1,
               ["[CPLUS-FFI]"], classification="FAIL-CLOSED")
    check_case("xtu_store_default_accepted",
               ["check"] + c("xtu_store_main.cp", "xtu_store_impl.c"), 0,
               classification="UNSUPPORTED")
    check_case("xtu_store_strict_fail_closed",
               ["check", "--strict"] + c("xtu_store_main.cp", "xtu_store_impl.c"),
               1, ["[CPLUS-FFI]"], classification="FAIL-CLOSED")
    check_case("unknown_release_default_silent", ["check"] + c("unknown_release.cp"), 0,
               ["release of pointer 'saved'"], classification="UNSUPPORTED")
    check_case("unknown_release_strict_fail_closed",
               ["check", "--strict"] + c("unknown_release.cp"), 1,
               ["provenance UNKNOWN", "release of pointer 'saved'"],
               classification="FAIL-CLOSED")
    check_case("unknown_release_fnptr_default",
               ["check"] + c("unknown_release_fnptr.cp"), 0,
               ["release of pointer 'saved'"], classification="UNSUPPORTED")
    check_case("unknown_release_fnptr_strict_fail_closed",
               ["check", "--strict"] + c("unknown_release_fnptr.cp"), 1,
               ["provenance UNKNOWN", "release of pointer 'saved'"],
               classification="FAIL-CLOSED")
    check_case("unknown_release_helper_default",
               ["check"] + c("unknown_release_helper.cp"), 0,
               classification="UNSUPPORTED")
    check_case("unknown_release_helper_strict_fail_closed",
               ["check", "--strict"] + c("unknown_release_helper.cp"), 1,
               ["provenance UNKNOWN", "through 'rel'"],
               classification="FAIL-CLOSED")
    check_case("known_release_helper_strict_ok",
               ["check", "--strict"] + c("helper_release_ok.cp"), 0)
    check_case("resource_strict_fail_closed",
               ["check", "--strict", "-I", CASES] +
               c("resource_main.cp", "resource_impl.cp"), 1,
               ["[CPLUS-FFI]"], classification="FAIL-CLOSED")
    build_and_run("resource_cross_tu_run",
                  c("resource_main.cp", "resource_impl.cp"),
                  "eat 5\nafter eat\ndrop 5\n")

    # --- C ABI: no standard layout change -------------------------------------
    abi_dir = os.path.join(OUT, "abi")
    os.makedirs(abi_dir, exist_ok=True)
    abi_src = os.path.join(abi_dir, "abi_probe.cp")
    with open(abi_src, "w") as f:
        f.write(
            "#include <cplus/cplus.h>\n"
            "struct Pair { int a; long b; };\n"
            "struct Pair gPair = { 1, 2 };\n"
            "int *gPtr;\n"
            "int main(void) { return gPtr != 0; }\n"
        )
    rc, out, err = run(["--no-werror", abi_src, "-o", os.path.join(abi_dir, "abi_probe")])
    ok = rc == 0
    detail = "build rc=%d" % rc
    records.append({"name": "abi_pointer_layout_builds", "passed": ok,
                    "classification": "FIXED", "detail": detail})
    print(("PASS " if ok else "FAIL ") + "abi_pointer_layout_builds [FIXED]: " + detail)

    failed = [r for r in records if not r["passed"]]
    with open(os.path.join(HERE, "results", "summary.json"), "w") as f:
        json.dump(records, f, indent=2)
    print("\n%d passed / %d failed" % (len(records) - len(failed), len(failed)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
