#!/usr/bin/env python3
"""Performance dimension smoke: the bounds_sum hot-path benchmark must compile
with the C+ bounds check active, run, and print its exact expected result.

The wall time is printed as an observation only; this script makes no timing
claim and is not a benchmark sample (a benchmark needs the 30/60 s sampling
rules from the crew guidance).
"""

import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EXPECTED = "bounds_sum 1350000000"


def main():
    cplus = sys.argv[1] if len(sys.argv) > 1 else os.environ.get("CPLUS_BIN", str(ROOT / "build" / "c+"))
    source = ROOT / "benchmarks" / "bounds_sum.c"
    with tempfile.TemporaryDirectory(prefix="cplus-perf-") as tmp:
        exe = Path(tmp) / "bounds_sum"
        built = subprocess.run(
            [cplus, "--no-werror", str(source), "-o", str(exe)],
            cwd=str(ROOT),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=120,
        )
        if built.returncode != 0:
            print(built.stdout.decode("utf-8", errors="replace"))
            print("FAIL: bounds_sum did not compile")
            return 1
        started = time.time()
        ran = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
        elapsed = time.time() - started
        out = ran.stdout.decode("utf-8", errors="replace").strip()
        if ran.returncode != 0:
            print("FAIL: bounds_sum exited %d: %s" % (ran.returncode, ran.stderr.decode("utf-8", errors="replace")))
            return 1
        if out != EXPECTED:
            print("FAIL: unexpected bounds_sum output %r (expected %r)" % (out, EXPECTED))
            return 1
        print("PASS: %s (wall %.3fs, observation only)" % (out, elapsed))
        return 0


if __name__ == "__main__":
    sys.exit(main())
