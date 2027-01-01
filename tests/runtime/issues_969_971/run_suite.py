#!/usr/bin/env python3
"""Regressions for runtime issues #969 and #971.

#969: print()/println() over-read a non-NUL-terminated char buffer because the
formatted string path called strlen() unconditionally.  Every print case is
compiled with AddressSanitizer + UBSan and must exit 0 with the exact expected
stdout and no sanitizer diagnostic.

#971: integer scan() parsed with base 0, so "010" stored 8 and "08" was
rejected.  Integer scanning must be decimal, matching %d/read_int.

#1044: printing a char-array struct member used __builtin_object_size type 0,
which reports the enclosing struct size for a decayed member and read into the
adjacent fields.  The bound must be the member subobject's own extent.

Usage:
    CPLUS_BIN=$PWD/build/c+ python3 tests/runtime/issues_969_971/run_suite.py
"""
from __future__ import annotations

import os
import pathlib
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[2]
CASES = HERE / "cases"
BIN = os.environ.get("CPLUS_BIN", str(ROOT / "build" / "c+"))
TIMEOUT = 120

SAN = ["--default", "--no-werror", "--sanitize=address,undefined"]

# (case, stdin, expected exit code, expected stdout, required stderr substring)
PRINT_CASES = [
    ("print_stack_unterminated.cp", "", 0, "abcd\n", ""),
    ("print_heap_unterminated.cp", "", 0, "abcd\n", ""),
    ("print_terminated_array.cp", "", 0, "hi\n", ""),
    ("print_direct_unterminated.cp", "", 0, "abcd\n", ""),
    ("print_struct_member.cp", "", 0, "Hi\nHi\nwxyz\n", ""),
    ("scan_decimal.cp", "010 08 -09 010 010\n", 0,
     "x=10 y=8 z=-9 u=10 ll=10\n", ""),
    ("scan_reject_hex.cp", "0x10\n", 109, "",
     "expected a valid integer"),
]


def run_case(tmp: pathlib.Path, case, stdin, want_rc, want_out, want_err):
    src = CASES / case
    exe = tmp / pathlib.Path(case).stem
    build = subprocess.run(
        [BIN, *SAN, str(src), "-o", str(exe)],
        capture_output=True, timeout=TIMEOUT, check=False)
    if build.returncode != 0:
        return False, "compile rc=%d: %s" % (
            build.returncode,
            (build.stdout + build.stderr).decode(errors="replace")[:400])
    try:
        proc = subprocess.run(
            [str(exe)], input=stdin.encode(), capture_output=True,
            timeout=TIMEOUT, check=False)
    except subprocess.TimeoutExpired:
        return False, "timed out"
    out = proc.stdout.decode(errors="replace")
    err = proc.stderr.decode(errors="replace")
    if proc.returncode != want_rc:
        return False, "rc=%d expected %d; stderr=%r" % (
            proc.returncode, want_rc, err[:400])
    if out != want_out:
        return False, "stdout=%r expected %r" % (out[:200], want_out)
    if "AddressSanitizer" in err or "UndefinedBehaviorSanitizer" in err:
        return False, "sanitizer diagnostic: %r" % err[:400]
    if want_err and want_err not in err:
        return False, "stderr does not contain %r: %r" % (want_err, err[:400])
    return True, ""


def main():
    if not pathlib.Path(BIN).is_file():
        print("missing c+ binary at " + BIN, file=sys.stderr)
        return 2
    passed = failed = 0
    with tempfile.TemporaryDirectory(prefix="cplus_969_971_") as tmp:
        for entry in PRINT_CASES:
            ok, detail = run_case(pathlib.Path(tmp), *entry)
            if ok:
                passed += 1
                print("ok   %s" % entry[0])
            else:
                failed += 1
                print("FAIL %s: %s" % (entry[0], detail))
    print("\nissues_969_971: %d cases, %d passed, %d failed" %
          (len(PRINT_CASES), passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
