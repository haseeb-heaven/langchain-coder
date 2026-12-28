#!/usr/bin/env python3
"""Regression tests for GitHub issue #833: failed builds must not leave stale
output files at the destination path (-o or derived default).

Every scenario first creates a real output from a successful build, then runs
a failing build targeting the same output and asserts the failure exit code
AND that the stale artifact is gone. Runs in DEFAULT, LEGACY and STRICT.

  CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/driver_issue_833/run_suite.py

No skips: every process has a hard timeout and a timeout is a FAIL.
Requires a built c+ binary.
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))
TIMEOUT = int(os.environ.get("CPLUS_ISSUE833_TIMEOUT", "60"))

GOOD = "int main(void){ return 42; }\n"
BAD_FRONTEND = (
    "int main(void){ int *p = cplus_alloc(sizeof(int)); if(!p) return 1; "
    "cplus_release(p); cplus_release(p); return 0; }\n"
)
BAD_SYNTAX = "int main(void){ return ; }\n"

FAILURES = []
PASSES = 0


def run(args, cwd, env=None):
    full_env = os.environ.copy()
    if env:
        full_env.update(env)
    try:
        p = subprocess.run([BIN] + args, cwd=cwd, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=TIMEOUT, env=full_env)
        return p.returncode, (p.stdout + p.stderr).decode("utf-8", "replace")
    except subprocess.TimeoutExpired as exc:
        out = ((exc.stdout or b"") + (exc.stderr or b"")).decode("utf-8", "replace")
        return "TIMEOUT", out


def check(name, cond, detail=""):
    global PASSES
    if cond:
        PASSES += 1
        print("PASS %s" % name)
    else:
        FAILURES.append((name, detail))
        print("FAIL %s%s" % (name, (": " + detail) if detail else ""))


def write(path, text):
    with open(path, "w") as fh:
        fh.write(text)


def make_sources(d):
    write(os.path.join(d, "good.cp"), GOOD)
    write(os.path.join(d, "bad_frontend.cp"), BAD_FRONTEND)
    write(os.path.join(d, "bad_syntax.c"), BAD_SYNTAX)


def build_good(d, flags, out="out"):
    rc, outp = run(flags + ["build", "good.cp", "-o", out], d)
    ok = rc == 0 and os.path.isfile(os.path.join(d, out))
    if ok:
        exe = os.path.join(d, out)
        r = subprocess.run([exe], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=TIMEOUT)
        ok = r.returncode == 42
    return ok, rc, outp


def main():
    if not os.path.isfile(BIN):
        print("FAIL: c+ binary not found at %s (set CPLUS_BIN)" % BIN)
        return 2

    modes = [("default", []), ("legacy", ["--legacy-c"]),
             ("strict", ["--strict"])]

    for mode_name, mode_flags in modes:
        d = tempfile.mkdtemp(prefix="cplus-issue833-%s-" % mode_name)
        try:
            make_sources(d)
            ok, rc, outp = build_good(d, mode_flags)
            check("%s: baseline good build writes output" % mode_name, ok,
                  "rc=%s out=%s" % (rc, outp[:300]))

            # Frontend/safety rejection leaves no stale executable.
            rc, outp = run(mode_flags + ["build", "bad_frontend.cp", "-o", "out"], d)
            check("%s: frontend failure exits non-zero" % mode_name, rc != 0,
                  "rc=%s out=%s" % (rc, outp[:300]))
            check("%s: frontend failure removes stale -o executable" % mode_name,
                  not os.path.exists(os.path.join(d, "out")),
                  "stale out present: %s" % outp[:300])

            # Backend compile failure leaves no stale executable.
            ok, rc, outp = build_good(d, mode_flags)
            check("%s: rebuild good output" % mode_name, ok,
                  "rc=%s out=%s" % (rc, outp[:300]))
            rc, outp = run(mode_flags + ["build", "bad_syntax.c", "-o", "out"], d)
            check("%s: backend compile failure exits non-zero" % mode_name, rc != 0,
                  "rc=%s" % rc)
            check("%s: backend compile failure removes stale -o executable" %
                  mode_name, not os.path.exists(os.path.join(d, "out")),
                  outp[:300])

            # `run` command failure leaves no stale executable.
            ok, rc, outp = build_good(d, mode_flags)
            check("%s: rebuild before run failure" % mode_name, ok,
                  "rc=%s out=%s" % (rc, outp[:300]))
            rc, outp = run(mode_flags + ["run", "bad_syntax.c", "-o", "out"], d)
            check("%s: run-command build failure exits non-zero" % mode_name,
                  rc != 0, "rc=%s" % rc)
            check("%s: run-command build failure removes stale executable" %
                  mode_name, not os.path.exists(os.path.join(d, "out")),
                  outp[:300])

            # Default output name (a.out) is removed on failure too.
            rc, outp = run(mode_flags + ["build", "good.cp"], d)
            check("%s: baseline default a.out build" % mode_name,
                  rc == 0 and os.path.isfile(os.path.join(d, "a.out")),
                  "rc=%s out=%s" % (rc, outp[:300]))
            rc, outp = run(mode_flags + ["build", "bad_syntax.c"], d)
            check("%s: default a.out removed after failed build" % mode_name,
                  rc != 0 and not os.path.exists(os.path.join(d, "a.out")),
                  "rc=%s out=%s" % (rc, outp[:300]))
        finally:
            shutil.rmtree(d, ignore_errors=True)

    # STRICT pass-through gate rejection (exit before backend runs).
    d = tempfile.mkdtemp(prefix="cplus-issue833-strictgate-")
    try:
        make_sources(d)
        ok, rc, outp = build_good(d, ["--strict"])
        check("strict-gate: baseline good build", ok, outp[:300])
        rc, outp = run(["--strict", "build", "good.cp", "-o", "out", "--",
                        "-include", "evil.h"], d)
        check("strict-gate: rejection exits non-zero", rc != 0, "rc=%s" % rc)
        check("strict-gate: rejection removes stale executable",
              not os.path.exists(os.path.join(d, "out")), outp[:300])
    finally:
        shutil.rmtree(d, ignore_errors=True)

    # Sanitizer capability probe rejection (platform dependent; assert only
    # when the probe actually rejects).
    d = tempfile.mkdtemp(prefix="cplus-issue833-san-")
    try:
        make_sources(d)
        ok, rc, outp = build_good(d, [])
        check("sanitizer: baseline good build", ok, outp[:300])
        rc, outp = run(["--sanitize=memory", "build", "good.cp", "-o", "out"], d)
        if rc != 0 and "not supported by the selected backend" in outp:
            check("sanitizer: failed probe removes stale executable",
                  not os.path.exists(os.path.join(d, "out")), outp[:300])
        elif rc == 0:
            check("sanitizer: supported msan build keeps output",
                  os.path.isfile(os.path.join(d, "out")), outp[:300])
        else:
            check("sanitizer: probe produced an unexpected result", False,
                  "rc=%s out=%s" % (rc, outp[:300]))
    finally:
        shutil.rmtree(d, ignore_errors=True)

    # `-c` explicit -o: stale object removed on frontend rejection.
    d = tempfile.mkdtemp(prefix="cplus-issue833-obj-")
    try:
        make_sources(d)
        rc, outp = run(["-c", "good.cp", "-o", "out.o"], d)
        check("object: baseline -c writes out.o",
              rc == 0 and os.path.isfile(os.path.join(d, "out.o")), outp[:300])
        rc, outp = run(["-c", "bad_frontend.cp", "-o", "out.o"], d)
        check("object: failed -c exits non-zero", rc != 0, "rc=%s" % rc)
        check("object: failed -c removes stale out.o",
              not os.path.exists(os.path.join(d, "out.o")), outp[:300])
    finally:
        shutil.rmtree(d, ignore_errors=True)

    # `-c` derived default object name (same stem, good then bad TU).
    d = tempfile.mkdtemp(prefix="cplus-issue833-objdefault-")
    try:
        write(os.path.join(d, "same.cp"), GOOD)
        write(os.path.join(d, "same.c"), BAD_SYNTAX)
        rc, outp = run(["-c", "same.cp"], d)
        check("object-default: baseline -c writes same.o",
              rc == 0 and os.path.isfile(os.path.join(d, "same.o")), outp[:300])
        rc, outp = run(["-c", "same.c"], d)
        check("object-default: failed -c exits non-zero", rc != 0, "rc=%s" % rc)
        check("object-default: failed -c removes stale same.o",
              not os.path.exists(os.path.join(d, "same.o")), outp[:300])
    finally:
        shutil.rmtree(d, ignore_errors=True)

    # Multi-TU `-c`: a failure in a later TU removes outputs of earlier TUs.
    d = tempfile.mkdtemp(prefix="cplus-issue833-multitu-")
    try:
        write(os.path.join(d, "a.cp"), "int helper(void){ return 1; }\n")
        write(os.path.join(d, "b.cp"), BAD_FRONTEND)
        rc, outp = run(["-c", "a.cp", "b.cp"], d)
        check("multi-tu: failed -c exits non-zero", rc != 0, "rc=%s" % rc)
        check("multi-tu: failed -c leaves no a.o",
              not os.path.exists(os.path.join(d, "a.o")), outp[:300])
    finally:
        shutil.rmtree(d, ignore_errors=True)

    # `-S` derived default assembly name removed on failure.
    d = tempfile.mkdtemp(prefix="cplus-issue833-asm-")
    try:
        write(os.path.join(d, "asm.cp"), GOOD)
        write(os.path.join(d, "asm.c"), BAD_SYNTAX)
        rc, outp = run(["-S", "asm.cp"], d)
        check("assembly: baseline -S writes asm.s",
              rc == 0 and os.path.isfile(os.path.join(d, "asm.s")), outp[:300])
        rc, outp = run(["-S", "asm.c"], d)
        check("assembly: failed -S exits non-zero", rc != 0, "rc=%s" % rc)
        check("assembly: failed -S removes stale asm.s",
              not os.path.exists(os.path.join(d, "asm.s")), outp[:300])
    finally:
        shutil.rmtree(d, ignore_errors=True)

    # `check` must not delete a file named by -o.
    d = tempfile.mkdtemp(prefix="cplus-issue833-check-")
    try:
        make_sources(d)
        write(os.path.join(d, "keep.bin"), "sentinel\n")
        rc, outp = run(["check", "good.cp", "-o", "keep.bin"], d)
        check("check: succeeds", rc == 0, outp[:300])
        with open(os.path.join(d, "keep.bin")) as fh:
            kept = fh.read()
        check("check: does not delete -o file", kept == "sentinel\n",
              "content=%r" % kept)
    finally:
        shutil.rmtree(d, ignore_errors=True)

    # An output path equal to an input source must never be removed.
    d = tempfile.mkdtemp(prefix="cplus-issue833-same-")
    try:
        write(os.path.join(d, "src.c"), BAD_SYNTAX)
        rc, outp = run(["build", "src.c", "-o", "src.c"], d)
        check("same-path: failed build exits non-zero", rc != 0, "rc=%s" % rc)
        with open(os.path.join(d, "src.c")) as fh:
            kept = fh.read()
        check("same-path: source file preserved", kept == BAD_SYNTAX,
              "content=%r" % kept)
    finally:
        shutil.rmtree(d, ignore_errors=True)

    print("\n%d passed, %d failed" % (PASSES, len(FAILURES)))
    for name, detail in FAILURES:
        print("FAILED: %s %s" % (name, detail))
    return 0 if not FAILURES else 1


if __name__ == "__main__":
    sys.exit(main())
