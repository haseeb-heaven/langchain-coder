#!/usr/bin/env python3
"""Deep-validation campaign regression suite.

Runs the minimal reproducers added by the P0/P1 campaign agents plus the P2
analyzer regressions on every CI pass.  Every assertion is exact: a rejected
program must exit 1 with a C+ diagnostic, a runtime trap must exit with the
documented code and message, and a clean program must print the exact stdout.
A crash, signal, timeout or missing compiler is reported as an infrastructure
failure, never as an expected rejection.

Run:
  CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/campaign_regression/run_suite.py
"""
import json
import os
import pathlib
import shlex
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[2]
CASES = HERE / "cases"
RESULTS = HERE / "results"
BIN = os.environ.get("CPLUS_BIN", str(ROOT / "build" / "c+"))
TIMEOUT = int(os.environ.get("CAMPAIGN_TIMEOUT", "60"))

STRICT = ["--strict", "--sanitize=none"]

RED = [
    dict(name="vla_return_element", accept_modes=("default", "strict")),
    dict(name="vla_return_array", accept_modes=("default", "strict")),
    dict(name="vla_return_alias", accept_modes=("default", "strict")),
    dict(name="vla_return_conditional", accept_modes=("default", "strict")),
    dict(name="vla_global_escape", accept_modes=("default", "strict")),
    dict(name="cast_oob", accept_modes=("strict",), diag="[CPLUS-BOUNDS]"),
]

RUN = [
    dict(name="vla_sizeof_ident", stdout="20 20 5\n"),
    dict(name="vla_multi_declarator", stdout="20 7\n"),
    dict(name="vla_runtime_lengths",
         stdout="1 4 4 0\n3 12 12 2\n5 20 20 4\n7 28 28 6\n"),
    dict(name="vla_type_sizeof", stdout="16 32\n"),
    dict(name="comma_operator", stdout="3 4 10\n"),
    dict(name="managed_loop_alloc", stdout="total=6\n"),
]

TRAP = [
    dict(name="ptr_arith_oob", exit_code=101,
         diag=("C+ runtime error: out-of-bounds pointer formation",
               "pointer offset 10 is outside [0, 4] elements")),
]


def run(argv):
    try:
        p = subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=TIMEOUT)
        return {"command": argv, "rc": p.returncode,
                "out": p.stdout.decode("utf-8", "replace"),
                "err": p.stderr.decode("utf-8", "replace"), "timeout": False}
    except subprocess.TimeoutExpired as exc:
        return {"command": argv, "rc": None,
                "out": (exc.stdout or b"").decode("utf-8", "replace"),
                "err": (exc.stderr or b"").decode("utf-8", "replace"),
                "timeout": True}


def check_reject(case):
    name = case["name"]
    src = str(CASES / (name + ".c"))
    modes = []
    if "default" in case["accept_modes"]:
        modes.append(("default", [BIN, "-fsyntax-only", src]))
    if "strict" in case["accept_modes"]:
        modes.append(("strict", [BIN, "-fsyntax-only", *STRICT, src]))
    reasons = []
    steps = []
    for label, argv in modes:
        r = run(argv)
        steps.append({"mode": label, **r})
        text = r["out"] + r["err"]
        if r["timeout"]:
            reasons.append("%s: timeout" % label)
        elif r["rc"] == 1:
            if case.get("diag"):
                if case["diag"] not in text:
                    reasons.append("%s: missing diagnostic %r" % (label, case["diag"]))
            elif "error: [CPLUS-" not in text:
                reasons.append("%s: rejected without a C+ diagnostic" % label)
        elif r["rc"] == 0:
            reasons.append("%s: accepted (expected C+ rejection)" % label)
        else:
            reasons.append("%s: INFRA compiler exited %s" % (label, r["rc"]))
    return {"name": name, "kind": "reject", "status": "PASS" if not reasons else "FAIL",
            "reasons": reasons, "steps": steps}


def check_run(case):
    name = case["name"]
    src = str(CASES / (name + ".c"))
    exe = str(RESULTS / (name + ".bin"))
    if os.path.exists(exe):
        os.unlink(exe)
    build = run([BIN, *STRICT, src, "-o", exe])
    reasons = []
    steps = [{"step": "build", **build}]
    if build["timeout"]:
        reasons.append("build timeout")
    elif build["rc"] == 0:
        r = run([exe])
        steps.append({"step": "run", **r})
        if r["timeout"]:
            reasons.append("run timeout")
        elif r["rc"] != 0:
            reasons.append("run rc=%s != 0" % r["rc"])
        elif r["out"] != case["stdout"]:
            reasons.append("stdout %r != %r" % (r["out"], case["stdout"]))
    elif build["rc"] > 1:
        reasons.append("INFRA build exited %s" % build["rc"])
    else:
        reasons.append("strict build rejected the program")
    return {"name": name, "kind": "run", "status": "PASS" if not reasons else "FAIL",
            "reasons": reasons, "steps": steps}


def check_trap(case):
    name = case["name"]
    src = str(CASES / (name + ".c"))
    exe = str(RESULTS / (name + ".bin"))
    if os.path.exists(exe):
        os.unlink(exe)
    build = run([BIN, *STRICT, src, "-o", exe])
    reasons = []
    steps = [{"step": "build", **build}]
    if build["timeout"]:
        reasons.append("build timeout")
    elif build["rc"] == 0:
        r = run([exe])
        steps.append({"step": "run", **r})
        if r["timeout"]:
            reasons.append("run timeout")
        elif r["rc"] != case["exit_code"]:
            reasons.append("run rc=%s != %s" % (r["rc"], case["exit_code"]))
        for text in case["diag"]:
            if text not in r["out"] + r["err"]:
                reasons.append("missing diagnostic %r" % text)
    elif build["rc"] > 1:
        reasons.append("INFRA build exited %s" % build["rc"])
    else:
        reasons.append("strict build failed")
    return {"name": name, "kind": "trap", "status": "PASS" if not reasons else "FAIL",
            "reasons": reasons, "steps": steps}


def check_stream_crt():
    """Run the stream-cache regression once the CRT unit test is present.

    The minimal reproducer added with the stream-reuse fix lives under
    tests/crt/unit/ and is also executed by run_unit_tests.sh; running it here
    keeps it in the campaign gate as well.
    """
    name = "stream_cache_reuse"
    src = ROOT / "tests" / "crt" / "unit" / "test_stream_reuse_tmpfile.c"
    if not src.exists():
        return {"name": name, "kind": "crt", "status": "SKIP",
                "reasons": ["tests/crt/unit/test_stream_reuse_tmpfile.c not present"], "steps": []}
    lib = ROOT / "build" / "safe" / "libcplus_safecrt.a"
    steps = []
    # Always refresh the archive so a stale local build cannot hide a new
    # runtime symbol (and CI/reused checkouts get the current sources).
    prep = run(["sh", str(ROOT / "scripts" / "build_safecrt.sh")])
    steps.append({"step": "build_safecrt", **prep})
    if prep["rc"] != 0 or prep["timeout"] or not lib.exists():
        return {"name": name, "kind": "crt", "status": "FAIL",
                "reasons": ["INFRA safecrt build failed rc=%s" % prep["rc"]], "steps": steps}
    cc = os.environ.get("CPLUS_CLANG", "clang")
    exe = str(RESULTS / "stream_reuse_tmpfile")
    argv = [cc, "-O2", "-std=c99", "-I" + str(ROOT), "-I" + str(ROOT / "stdlib" / "safe"),
            "-I" + str(ROOT / "third_party" / "safeclib" / "include"),
            "-I" + str(ROOT / "third_party" / "intel-safestringlib" / "include"),
            str(src), str(lib), "-lm", "-pthread", "-o", exe]
    b = run(argv)
    steps.append({"step": "build", **b})
    reasons = []
    if b["rc"] != 0 or b["timeout"]:
        reasons.append("INFRA stream test build failed rc=%s" % b["rc"])
    else:
        r = run([exe])
        steps.append({"step": "run", **r})
        if r["rc"] != 0 or r["timeout"]:
            reasons.append("stream cache test exited %s" % r["rc"])
    return {"name": name, "kind": "crt",
            "status": "PASS" if not reasons else "FAIL", "reasons": reasons, "steps": steps}


def main():
    if not os.path.exists(BIN):
        print("INFRA: C+ compiler not found at %s" % BIN)
        return 2
    RESULTS.mkdir(parents=True, exist_ok=True)
    records = []
    for case in RED:
        records.append(check_reject(case))
    for case in RUN:
        records.append(check_run(case))
    for case in TRAP:
        records.append(check_trap(case))
    records.append(check_stream_crt())
    for rec in records:
        print("%-24s %s%s" % (rec["name"], rec["status"],
                              "" if not rec["reasons"] else " (" + "; ".join(rec["reasons"]) + ")"))
    passed = sum(1 for r in records if r["status"] == "PASS")
    skipped = sum(1 for r in records if r["status"] == "SKIP")
    failed = len(records) - passed - skipped
    summary = {"compiler": BIN, "cases": len(records), "passed": passed,
               "skipped": skipped, "failed": failed, "records": records}
    (RESULTS / "summary.json").write_text(json.dumps(summary, indent=2) + "\n")
    print("campaign_regression: %d passed, %d failed, %d skipped, %d total" %
          (passed, failed, skipped, len(records)))
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
