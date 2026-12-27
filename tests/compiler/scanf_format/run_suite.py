#!/usr/bin/env python3
"""Deterministic regressions for scanf format parsing (issue #810).

Every case is checked with `c+ -fsyntax-only` in DEFAULT and STRICT mode only:
no build, no run, no network. Negative cases require the analyzer's own
diagnostic fragment (and, where useful, a minimum occurrence count) so an
unrelated warning cannot make a case pass.

Usage:
    CPLUS_BIN=/path/to/c+ python3 tests/compiler/scanf_format/run_suite.py
    CPLUS_BIN=/path/to/c+ python3 tests/compiler/scanf_format/run_suite.py neg_unbounded_s
"""
import os
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))
HERE = os.path.dirname(os.path.abspath(__file__))
CASES_DIR = os.path.join(HERE, "cases")

# (case file, must_reject, required_output_fragment, minimum occurrences)
CASES = [
    # Escaped percent is not a conversion.
    ("pos_escaped_percent.cp", False, "", 0),
    ("pos_escaped_then_bounded.cp", False, "", 0),
    # Bounded string and scanset conversions are accepted.
    ("pos_bounded_s.cp", False, "", 0),
    ("pos_bounded_scanset.cp", False, "", 0),
    ("pos_bounded_negated_scanset.cp", False, "", 0),
    # Assignment suppression consumes no variadic argument, including scansets.
    ("pos_suppressed_s.cp", False, "", 0),
    ("pos_suppressed_bounded.cp", False, "", 0),
    ("pos_suppressed_alignment.cp", False, "", 0),
    ("pos_multiple.cp", False, "", 0),
    # A truncated conversion is ignored without a bogus bound diagnostic.
    ("pos_incomplete.cp", False, "", 0),
    # Unbounded string and scanset conversions are diagnosed.
    ("neg_unbounded_s.cp", True, "unbounded '%s' in scanf", 1),
    ("neg_unbounded_scanset.cp", True, "unbounded '%[a-z]' in scanf", 1),
    ("neg_unbounded_negated_scanset.cp", True,
     "unbounded '%[^a-z]' in scanf", 1),
    ("neg_escaped_then_unbounded.cp", True, "unbounded '%s' in scanf", 1),
    ("neg_multiple.cp", True, "unbounded '%s' in scanf", 2),
    # Bounded widths still respect the destination capacity.
    ("neg_width_scanset_exceeds.cp", True,
     "scanf field width 9 for '%9[a-z]' exceeds destination 'buf'", 1),
    # Suppressed conversions must not shift argument alignment.
    ("neg_suppressed_alignment.cp", True,
     "scanf field width 9 for '%s' exceeds destination 'buf'", 1),
    # A width that cannot be represented is rejected without wrapping.
    ("neg_huge_width.cp", True,
     "scanf field width for '%s' overflows", 1),
    # Wide-character destinations are measured in wchar_t elements.
    ("neg_unbounded_ls.cp", True, "unbounded '%ls' in scanf", 1),
    ("pos_bounded_ls.cp", False, "", 0),
    ("neg_width_ls_exceeds.cp", True,
     "scanf field width 8 for '%ls' exceeds destination 'wbuf' of 8 elements",
     1),
    ("neg_unbounded_lscanset.cp", True, "unbounded '%l[a-z]' in scanf", 1),
    ("pos_bounded_lscanset.cp", False, "", 0),
]


def run_case(name, reject, fragment, count):
    path = os.path.join(CASES_DIR, name)
    modes = ["--default", "--strict"]
    for mode in modes:
        if name == "pos_incomplete.cp":
            # Clang's own -Wformat flags the truncated conversion; bypass
            # warning-as-error and assert the C+ bound analysis says nothing.
            cmd = [BIN, "-fsyntax-only", "--no-werror", "--sanitize=none", path]
            result = subprocess.run(cmd, capture_output=True, check=False,
                                    timeout=60)
            output = (result.stdout + result.stderr).decode(errors="replace")
            if result.returncode != 0:
                return False, "%s: rc=%d output=%r" % (
                    mode, result.returncode, output[:400])
            if ("CPLUS-BOUNDS" in output or "CPLUS-ARITH" in output or
                    "unbounded '" in output):
                return False, "%s: unexpected scanf diagnostic: %r" % (
                    mode, output[:400])
            continue
        cmd = [BIN, "-fsyntax-only", mode, "--sanitize=none", path]
        result = subprocess.run(cmd, capture_output=True, check=False,
                                timeout=60)
        output = (result.stdout + result.stderr).decode(errors="replace")
        ok = result.returncode != 0 if reject else result.returncode == 0
        if reject:
            ok = ok and result.returncode == 1
        if fragment:
            ok = ok and output.count(fragment) >= count
        if not ok:
            return False, "%s: rc=%d output=%r" % (
                mode, result.returncode, output[:500])
    return True, ""


def main():
    if not os.path.exists(BIN):
        print("missing c+ binary at " + BIN, file=sys.stderr)
        return 2
    selected = sys.argv[1:]
    cases = [case for case in CASES if not selected or
             case[0] in selected or case[0][:-3] in selected]
    if not cases:
        print("unknown case(s): " + ", ".join(selected), file=sys.stderr)
        return 2
    passed = failed = 0
    for name, reject, fragment, count in cases:
        ok, detail = run_case(name, reject, fragment, count)
        if ok:
            passed += 1
            print("ok   %s" % name)
        else:
            failed += 1
            print("FAIL %s: %s" % (name, detail))
    print("\nscanf_format: %d cases, %d passed, %d failed" %
          (len(cases), passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
