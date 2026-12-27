#!/usr/bin/env python3
"""Concurrency regression reproducers for #814 and the localtime finding.

Each fixture in cases/ is compiled with the repository `c+` in two modes:
DEFAULT (`-fsyntax-only --sanitize=none`) and STRICT
(`-fsyntax-only --strict --sanitize=none`). A race fixture passes only when
STRICT rejects it with the expected `[CPLUS-RACE]` diagnostic and DEFAULT
reports the same race as a warning (non-fatal). A safe control passes only
when both modes accept it without a DETECTED race diagnostic.

Run: CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/concurrency_issue_tests/run_cases.py [case ...]
"""
import datetime
import json
import os
import platform
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))
CASE_DIR = os.path.join(HERE, "cases")
OUT = os.path.join(HERE, "results")

def write_diag(loc, thread="w"):
    return (f"DETECTED unsynchronized write to shared location '{loc}' "
            f"in thread function '{thread}'")


CASES = [
    {
        "name": "addr_of_global",
        "kind": "race",
        "must": [write_diag("g")],
    },
    {
        "name": "addr_of_global_copied_pointer",
        "kind": "race",
        "must": [write_diag("g")],
    },
    {
        "name": "addr_of_global_struct_member",
        "kind": "race",
        "must": [write_diag("gp.first")],
    },
    {
        "name": "addr_of_global_struct_then_member",
        "kind": "race",
        "must": [write_diag("gp.second")],
    },
    {
        "name": "addr_of_global_array_element",
        "kind": "race",
        "must": [write_diag("ga[]")],
    },
    {
        "name": "casted_parenthesised_addr_of",
        "kind": "race",
        "must": [write_diag("g")],
    },
    {
        "name": "direct_deref_of_addr_of",
        "kind": "race",
        "must": [write_diag("g")],
    },
    {
        "name": "pointer_reassignment_to_global",
        "kind": "race",
        "must": [write_diag("g")],
    },
    {
        "name": "nested_scope_shadowed_pointer",
        "kind": "race",
        "must": [write_diag("g")],
    },
    {
        "name": "nested_scope_shadowed_globals",
        "kind": "race",
        "must": [write_diag("g"), write_diag("h")],
    },
    {
        "name": "two_threads_direct_and_addr_of",
        "kind": "race",
        "must": [write_diag("g", "w2")],
    },
    {
        "name": "localtime_two_threads",
        "kind": "external",
        "symbol": "localtime",
    },
    {
        "name": "gmtime_two_threads",
        "kind": "external",
        "symbol": "gmtime",
    },
    {
        "name": "safe_local_address_alias",
        "kind": "safe",
    },
    {
        "name": "safe_pointer_reassignment_clears_alias",
        "kind": "safe",
    },
    {
        "name": "safe_locked_alias",
        "kind": "safe",
    },
    {
        "name": "safe_extern_control",
        "kind": "safe",
    },
    {
        "name": "safe_nested_scope_shadow_control",
        "kind": "safe",
    },
]


def run(argv, timeout=90):
    try:
        p = subprocess.run(argv, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, text=True, timeout=timeout)
        return p.returncode, p.stdout, p.stderr, False
    except subprocess.TimeoutExpired as e:
        return None, (e.stdout or ""), (e.stderr or ""), True


def compile_case(path, strict):
    cmd = [BIN, "-fsyntax-only"]
    if strict:
        cmd.append("--strict")
    cmd += ["--sanitize=none", path]
    rc, out, err, timed_out = run(cmd)
    return {
        "command": cmd,
        "rc": rc,
        "output": (out + err).strip(),
        "timed_out": timed_out,
    }


def check_case(case):
    path = os.path.join(CASE_DIR, case["name"] + ".c")
    strict = compile_case(path, True)
    default = compile_case(path, False)
    kind = case["kind"]

    if kind == "race":
        must = case["must"]
        strict_ok = (not strict["timed_out"] and strict["rc"] != 0 and
                     "error: [CPLUS-RACE] DETECTED" in strict["output"] and
                     all(m in strict["output"] for m in must))
        default_detected = "warning: [CPLUS-RACE] DETECTED" in default["output"]
        default_ok = (not default["timed_out"] and default_detected and
                      all(m in default["output"] for m in must))
        strict_note = ("REJECT" if strict["rc"] not in (0, None)
                       else "ACCEPT")
        default_note = "WARN" if default_detected else "NO-DIAG"
        detail = (f"strict={strict_note}(rc={strict['rc']}) "
                  f"default={default_note}(rc={default['rc']})")
        if not strict_ok:
            missing = [m for m in must if m not in strict["output"]]
            detail += f" missing_strict={missing}"
        if not default_ok:
            missing = [m for m in must if m not in default["output"]]
            detail += f" missing_default={missing}"
        ok = strict_ok and default_ok
    elif kind == "external":
        sym = case["symbol"]
        strict_ok = (not strict["timed_out"] and strict["rc"] != 0 and
                     "CPLUS-RACE" in strict["output"] and
                     sym in strict["output"])
        default_warned = "warning: [CPLUS-RACE] DETECTED" in default["output"]
        default_diag = (default_warned or
                        "[CPLUS-RACE] NOT ESTABLISHED" in default["output"])
        default_ok = (not default["timed_out"] and default["rc"] == 0 and
                      default_diag)
        strict_note = ("REJECT" if strict["rc"] not in (0, None)
                       else "ACCEPT")
        default_note = ("WARN" if default_warned
                        else ("NOTE" if default_diag else "NO-DIAG"))
        detail = (f"strict={strict_note}(rc={strict['rc']}) "
                  f"default={default_note}(rc={default['rc']})")
        if not strict_ok:
            detail += f" expected_strict=CPLUS-RACE+{sym}"
        ok = strict_ok and default_ok
    else:
        det = "CPLUS-RACE] DETECTED"
        strict_ok = (not strict["timed_out"] and strict["rc"] == 0 and
                     det not in strict["output"])
        default_ok = (not default["timed_out"] and default["rc"] == 0 and
                      det not in default["output"])
        strict_note = ("ACCEPT" if strict["rc"] == 0 else "REJECT")
        default_note = ("ACCEPT" if default["rc"] == 0 else "REJECT")
        if det in strict["output"] or det in default["output"]:
            strict_note += "+DETECTED"
        detail = (f"strict={strict_note}(rc={strict['rc']}) "
                  f"default={default_note}(rc={default['rc']})")
        ok = strict_ok and default_ok

    return {
        "name": case["name"],
        "kind": kind,
        "passed": ok,
        "detail": detail,
        "strict": strict,
        "default": default,
    }


def main():
    if not os.path.isfile(BIN):
        print(f"INFRA: c+ binary not found: {BIN}")
        return 2
    if not os.access(BIN, os.X_OK):
        print(f"INFRA: c+ binary is not executable: {BIN}")
        return 2
    os.makedirs(OUT, exist_ok=True)
    wanted = set(sys.argv[1:])
    cases = [c for c in CASES if not wanted or c["name"] in wanted]
    if wanted and {c["name"] for c in cases} != wanted:
        print(f"INFRA: unknown case names: {sorted(wanted - {c['name'] for c in cases})}")
        return 2

    records = []
    for case in cases:
        rec = check_case(case)
        records.append(rec)
        print(("PASS " if rec["passed"] else "FAIL ") +
              f"{rec['name']}: {rec['detail']}")

    passed = sum(1 for r in records if r["passed"])
    failed = len(records) - passed
    with open(os.path.join(OUT, "summary.json"), "w") as f:
        json.dump({
            "generated": datetime.datetime.now(
                datetime.timezone.utc).isoformat(),
            "platform": platform.platform(),
            "compiler": BIN,
            "passed": passed,
            "failed": failed,
            "records": records,
        }, f, indent=2)
    with open(os.path.join(OUT, "summary.txt"), "w") as f:
        for r in records:
            f.write(("PASS " if r["passed"] else "FAIL ") +
                    f"{r['name']}: {r['detail']}\n")
        f.write(f"\n{passed} passed / {failed} failed\n")
    print(f"\n{passed} passed / {failed} failed")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
