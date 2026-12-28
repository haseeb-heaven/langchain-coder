#!/usr/bin/env python3
"""Static structural regressions for issue #235 (no `c+` build required).

The gate-bypass fixes are small enough that a structural guard is
deterministic: it checks the exact invariants that were violated.

  1. Short-option allow-list tests (-I/-D/-L/-l) inspect the RAW token, never
     normalizeFlag()'s double-dash-folded form (--ld-path used to pose as -l).
  2. Language selectors (-x and --language) are recognized by both
     stripLanguageFlags() and extraArgsChangeParse().
  3. sanitizerSupported() creates every file with O_EXCL|0600 and uses
     ExecuteAndWait with redirects; no shell command or derived log path.

Run: python3 tests/compiler/driver_issue_235/source_guard.py
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
DRIVER = os.path.join(ROOT, "compiler", "Driver", "Driver.cpp")

FAILURES = []


def check(ok, message):
    if not ok:
        FAILURES.append(message)


def between(text, start, end):
    i = text.index(start)
    j = text.index(end, i)
    return text[i:j]


def main():
    with open(DRIVER, encoding="utf-8") as fh:
        text = fh.read()

    san = between(text, "static bool sanitizerSupported(",
                  "/// Issue #34: warnings are errors")
    check("system(" not in san,
          "sanitizerSupported still shells out through system()")
    check(san.count("createTemporaryFile(") >= 4,
          "sanitizerSupported must create source, exe and both logs with "
          "createTemporaryFile (O_EXCL)")
    check(san.count("TempFile ") >= 4,
          "sanitizerSupported must guard every probe temp file with TempFile")
    check(san.count("ExecuteAndWait(") >= 2,
          "sanitizerSupported must use ExecuteAndWait for compile and probe")
    check("2>" not in san and " > " not in san,
          "sanitizerSupported still derives shell redirection paths")

    strict = between(text, "static bool strictSafePassthroughAllowed(",
                     "/// The driver reserves the CPLUS* gate macros")
    check('raw.starts_with("@")' in strict,
          "STRICT response-file check must inspect the raw token")
    check("const bool longForm" in strict and
          'raw.starts_with("--")' in strict,
          "STRICT allow-list must reject double-dash long forms from the raw "
          "token before normalization")
    check("if (longForm)" in strict,
          "STRICT allow-list must have an explicit raw long-form gate")
    if "if (longForm)" in strict and 'if (s == "-I"' in strict:
        check(strict.index("if (longForm)") < strict.index('if (s == "-I"'),
              "STRICT long-form gate must run before normalized short options")
    check('raw == "--sysroot"' in strict and
          'raw.starts_with("--sysroot=")' in strict,
          "STRICT must allow only the explicit --sysroot long form")

    parse = between(text, "static bool extraArgsChangeParse(",
                    "/// Clang's `--ld-path=` selects the linker")
    check('raw == "--language"' in parse and
          'raw.starts_with("--language=")' in parse,
          "extraArgsChangeParse must recognize --language and --language=")
    check('a == "-x"' in parse, "extraArgsChangeParse must recognize -x")
    link_strip = between(
        text, "// Strip only language-selection flags (-x/--language).",
        "if (needsSafeLibs")
    check('a == "-x" || a == "--language"' in link_strip,
          "link-arg stripping must remove -x/--language with their operand")
    check('a.starts_with("--language=")' in link_strip,
          "link-arg stripping must remove --language=")
    check("a[1] == 'x'" in link_strip,
          "link-arg stripping must remove joined -x<lang>")

    if FAILURES:
        for f in FAILURES:
            print("FAIL: %s" % f)
        print("%d structural check(s) failed" % len(FAILURES))
        return 1
    print("driver issue #235 source guard: 0 failures")
    return 0


if __name__ == "__main__":
    sys.exit(main())
