#!/usr/bin/env python3
"""Regression suite for ownership/contract analysis (issue #837).

The STRICT unverified-extern gate must treat a pointer nested inside an
`_Atomic` type (directly, in a nested struct, union, or a returned aggregate)
as a safety-relevant pointer effect, exactly like a plain pointer field.
`_Atomic(int)` (no pointer) must remain accepted, and LEGACY mode must keep
its documented no-analysis disclosure.

Run:
    CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/ownership_contracts/run_suite.py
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
FIXTURES = os.path.join(HERE, "fixtures")
OUT = os.path.join(HERE, "results")
TIMEOUT = 60

# (name, fixture, extra args, expected rc, required substring)
CASES = [
    ("strict_atomic_struct", "atomic_pointer_struct.c",
     ["--strict", "--sanitize=none"], 1,
     "[CPLUS-FFI] function 'evil_atomic'"),
    ("strict_atomic_nested", "atomic_pointer_nested.c",
     ["--strict", "--sanitize=none"], 1,
     "[CPLUS-FFI] function 'evil_nested'"),
    ("strict_atomic_union", "atomic_pointer_union.c",
     ["--strict", "--sanitize=none"], 1,
     "[CPLUS-FFI] function 'evil_union'"),
    ("strict_atomic_return", "atomic_pointer_return.c",
     ["--strict", "--sanitize=none"], 1,
     "[CPLUS-FFI] function 'evil_ret'"),
    ("strict_plain_struct_control", "plain_pointer_struct.c",
     ["--strict", "--sanitize=none"], 1,
     "[CPLUS-FFI] function 'evil_plain'"),
    ("strict_atomic_scalar_ok", "atomic_scalar_struct.c",
     ["--strict", "--sanitize=none"], 0, ""),
    ("default_atomic_struct", "atomic_pointer_struct.c",
     ["--default", "--sanitize=none"], 0, ""),
    ("legacy_atomic_struct_disclosed", "atomic_pointer_struct.c",
     ["--strict", "--legacy-c", "--sanitize=none"], 0,
     "[CPLUS-LEGACY] STRICT mode has no effect with --legacy-c"),
]


def run(cmd):
    try:
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=TIMEOUT, text=True)
        return p.returncode, p.stdout + p.stderr, False
    except subprocess.TimeoutExpired:
        return None, "", True


def main():
    os.makedirs(OUT, exist_ok=True)
    if not os.path.isfile(BIN):
        print("missing c+ binary at %s" % BIN, file=sys.stderr)
        return 1
    rows = []
    failed = 0
    for name, fixture, extra, want_rc, want_text in CASES:
        src = os.path.join(FIXTURES, fixture)
        cmd = [BIN, "-fsyntax-only"] + extra + [src]
        rc, output, timed_out = run(cmd)
        ok = (not timed_out and rc == want_rc and
              (not want_text or want_text in output))
        if not ok:
            failed += 1
        rows.append({
            "case": name,
            "status": "PASS" if ok else "FAIL",
            "command": cmd,
            "exit_code": rc,
            "timed_out": timed_out,
            "required": want_text,
            "output": output.strip()[:2000],
        })
        print("%-34s %s" % (name, "PASS" if ok else "FAIL"))
    payload = {
        "generated": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "host": platform.platform(),
        "compiler": BIN,
        "cases": len(rows),
        "failed": failed,
        "results": rows,
    }
    with open(os.path.join(OUT, "summary.json"), "w") as f:
        json.dump(payload, f, indent=2)
    print("ownership_contracts: %d cases, %d failures" % (len(rows), failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
