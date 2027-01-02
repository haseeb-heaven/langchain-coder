#!/usr/bin/env python3
"""Regression suite: a dereference of a managed pointer must be checked.

Three misses measured in report CPLU-299 are covered here:

  u2  read of a freed object reached through a global table + a small getter
      -> ``c+ check --strict`` rejects it, and the lowered C traps at run time
         (exit 103, ``C+ runtime error: use-after-free``);
  u4  read through ``slice::raw_data()`` after the vector storage was dropped
      -> the runtime guard traps;
  u7  policy pool slot read after ``cplus_stl_release``
      -> the runtime guard traps.

Each miss has a negative control that must NOT be flagged: the same read while
the allocation is live must pass ``c+ check --strict`` and print the live
value.  Hard timeouts, exact exit codes and exact diagnostic substrings; no
skips and no ``|| true``.  The runtime cases build with ``--no-werror`` (the
documented diagnostic-only opt-out, which leaves the analysis and the runtime
check in place) so the binary runs even when the static checker also reports
the defect.
"""
import json
import os
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))
HERE = os.path.dirname(os.path.abspath(__file__))
FIX = os.path.join(HERE, "fixtures")
OUT = os.path.join(HERE, "results")
os.makedirs(OUT, exist_ok=True)

CHECK_TIMEOUT = 60
BUILD_TIMEOUT = 90
RUN_TIMEOUT = 15
INCLUDES = ["-I", os.path.join(ROOT, "runtime", "include"), "-I", ROOT]


def run(cmd, timeout):
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        return p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired:
        return None, "", "timeout"


def main():
    results = []

    def record(name, ok, detail):
        results.append({"case": name, "status": "PASS" if ok else "FAIL",
                        "detail": detail})
        print(("PASS " if ok else "FAIL ") + name + ": " + detail)

    # --- static: strict check rejects the getter read, accepts the live read
    rc, out, err = run([BIN, "check", "--strict", "--sanitize=none"] + INCLUDES +
                       [os.path.join(FIX, "u2_getter_read.cp")], CHECK_TIMEOUT)
    text = out + err
    ok = (rc == 1 and
          "use-after-free: dereference of released pointer 'q'" in text)
    record("u2_getter_read_static", ok,
           "rc=%r, diagnostic present=%r" %
           (rc, "use-after-free: dereference of released pointer 'q'" in text))

    rc, out, err = run([BIN, "check", "--strict", "--sanitize=none"] + INCLUDES +
                       [os.path.join(FIX, "u2_getter_live.cp")], CHECK_TIMEOUT)
    text = out + err
    ok = rc == 0 and "error:" not in text
    record("u2_getter_live_static_control", ok,
           "rc=%r, errors=%r" % (rc, "error:" in text))

    # --- runtime: the freed read traps, the live read prints its value
    runtime_cases = [
        # The direct u2 shape is refused at compile time by the static check
        # above; the branch-release variant reaches the same table + getter
        # read at run time and must trap there.
        ("u2_getter_branch_release_runtime", "u2_getter_branch_release.cp", 103,
         "C+ runtime error: use-after-free", None),
        ("u4_slice_raw_data_runtime", "u4_slice_raw_data.cp", 103,
         "C+ runtime error: use-after-free", None),
        ("u7_pool_slot_runtime", "u7_pool_slot.cp", 103,
         "C+ runtime error: use-after-free", None),
        # Issue #1093: a release through an alias arms the guard on the
        # original name.
        ("alias_release_runtime", "alias_release.cp", 103,
         "C+ runtime error: use-after-free", None),
        # Issue #1094: dereference of a getter call result and a dereference
        # inside a callee that received the managed pointer.
        ("call_deref_runtime", "call_deref.cp", 103,
         "C+ runtime error: use-after-free", None),
        ("param_deref_runtime", "param_deref.cp", 103,
         "C+ runtime error: use-after-free", None),
        # Issue #1096: double release of a pool slot is refused (104) and the
        # free list is not corrupted.
        ("pool_double_release_runtime", "pool_double_release.cp", 104,
         "stl pool: slot released twice", None),
        ("u2_getter_live_runtime_control", "u2_getter_live.cp", 0, None, "42\n"),
        ("alias_release_live_runtime_control", "alias_release_live.cp", 0,
         None, "alias_live=42\n"),
        ("call_deref_live_runtime_control", "call_deref_live.cp", 0, None,
         "call_live=77\n"),
        ("param_deref_live_runtime_control", "param_deref_live.cp", 0, None,
         "param_live=55\n"),
        ("u7_pool_live_runtime_control", "u7_pool_live.cp", 0, None,
         "first=42 released=0 second=7\n"),
    ]
    for name, fixture, want_rc, want_err, want_out in runtime_cases:
        binary = os.path.join(OUT, name)
        if os.path.exists(binary):
            os.remove(binary)
        rc_b, out_b, err_b = run([BIN, "--no-werror"] + INCLUDES +
                                 [os.path.join(FIX, fixture), "-o", binary],
                                 BUILD_TIMEOUT)
        if rc_b != 0 or not os.path.exists(binary):
            record(name, False, "build failed rc=%r stderr=%r" %
                   (rc_b, err_b[-400:]))
            continue
        rc_r, out_r, err_r = run([binary], RUN_TIMEOUT)
        ok = rc_r == want_rc
        if want_err is not None:
            ok = ok and (want_err in err_r)
        if want_out is not None:
            ok = ok and (out_r == want_out)
        record(name, ok,
               "exit=%r stdout=%r stderr-tail=%r" %
               (rc_r, out_r, err_r.strip().splitlines()[-1] if err_r.strip()
                else ""))

    failed = [r for r in results if r["status"] != "PASS"]
    summary = {"total": len(results), "passed": len(results) - len(failed),
               "failed": len(failed), "cases": results}
    with open(os.path.join(OUT, "summary.json"), "w") as fh:
        json.dump(summary, fh, indent=1)
    with open(os.path.join(OUT, "summary.txt"), "w") as fh:
        for r in results:
            fh.write("%s %s: %s\n" % (r["status"], r["case"], r["detail"]))
        fh.write("total=%d passed=%d failed=%d\n" %
                 (summary["total"], summary["passed"], summary["failed"]))
    print("total=%d passed=%d failed=%d" % (summary["total"],
                                           summary["passed"],
                                           summary["failed"]))
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
