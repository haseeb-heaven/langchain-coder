#!/usr/bin/env python3
"""Pinned reproducers for the CPLU-126 concurrency/robustness investigation.

Each case pins the observed behaviour at the recorded HEAD.  A `gap` pin
documents a defect that is still open; when a fix lands, change that pin to
the corrected expectation.  Exit 0 only when every pin matches.
"""
import os
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))


def run(args, timeout=60):
    p = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       text=True, timeout=80 if timeout is None else timeout)
    return p.returncode, p.stdout + p.stderr


def check(sources, extra_args, want_rc, want=(), forbid=()):
    cmd = [BIN, "check"] + extra_args + [os.path.join(HERE, s) for s in sources]
    rc, out = run(cmd)
    ok = rc == want_rc
    ok = ok and all(w in out for w in want)
    ok = ok and not any(f in out for f in forbid)
    return ok, rc, out


def build_run(src, opt, arg="arg"):
    with tempfile.TemporaryDirectory() as td:
        exe = os.path.join(td, "app")
        rc, out = run([BIN, "--default", "--no-werror", "--sanitize=none", opt,
                       os.path.join(HERE, src), "-o", exe])
        if rc != 0:
            return rc, out
        return run([exe, arg])


def main():
    failures = []
    def report(name, ok, detail):
        print(("PASS " if ok else "FAIL ") + name + ": " + detail)
        if not ok:
            failures.append(name)

    # Data races: entry discovery, host writer/worker reader.
    for s in ("race_entry_cast.cp", "race_entry_addrof.cp", "race_wrapper_spawn.cp"):
        ok, rc, out = check([s], ["--strict", "--sanitize=none"], 1,
                            want=("[CPLUS-RACE] DETECTED",))
        report(s, ok, f"fixed rc={rc}")

    ok, rc, out = check(["race_main_writer_reader.cp"],
                        ["--strict", "--sanitize=none"], 0,
                        forbid=("[CPLUS-RACE] DETECTED",))
    report("race_main_writer_reader.cp", ok, f"fixed rc={rc}")

    ok, rc, out = check(["race_positive_unlocked.cp"],
                        ["--strict", "--sanitize=none"], 1,
                        want=("[CPLUS-RACE] DETECTED",))
    report("race_positive_unlocked.cp", ok, f"control rc={rc}")

    ok, rc, out = check(["race_helper_lock.cp"], ["--strict", "--sanitize=none"], 1,
                        want=("mutex 'm' is never unlocked",), forbid=("DETECTED unsynchronized",))
    report("race_helper_lock.cp", ok, f"gap-fp rc={rc}")

    ok, rc, out = check(["race_xtu_main.cp", "race_xtu_bump.cp"],
                        ["--strict", "--sanitize=none"], 1,
                        want=("has no body in this translation unit",))
    report("race_xtu", ok, f"fail-closed rc={rc}")

    # Cross-TU callback release.
    ok, rc, out = check(["xtu_callback_main.cp", "xtu_callback_helper.cp"],
                        ["--sanitize=none"], 1, want=("use-after-free",))
    report("xtu_callback default", ok, f"fixed rc={rc}")
    ok, rc, out = check(["xtu_callback_main.cp", "xtu_callback_helper.cp"],
                        ["--strict", "--sanitize=none"], 1,
                        want=("use-after-free", "[CPLUS-FFI]"))
    report("xtu_callback strict", ok, f"fixed rc={rc}")
    ok, rc, out = check(["xtu_callback_same_tu.cp"], ["--sanitize=none"], 1,
                        want=("use-after-free",))
    report("xtu_callback_same_tu", ok, f"control rc={rc}")
    ok, rc, out = check(["xtu_direct_main.cp", "xtu_direct_helper.cp"],
                        ["--sanitize=none"], 1, want=("use-after-free",))
    report("xtu_direct", ok, f"control rc={rc}")

    # Arithmetic gaps.
    rc, out = build_run("arith_shl64_overflow.cp", "--debug")
    report("arith_shl64_overflow.cp", rc == 0 and out.strip() == "0",
           f"gap run_rc={rc} out={out.strip()!r}")
    rc, out = build_run("arith_shl64_ok.cp", "--debug")
    report("arith_shl64_ok.cp", rc == 0 and out.strip() == "4294967296",
           f"control run_rc={rc} out={out.strip()!r}")

    rc, out = build_run("arith_calloc_overflow.cp", "--debug")
    report("arith_calloc_overflow.cp", rc == 0 and out.strip() == "null",
           f"gap run_rc={rc} out={out.strip()!r}")
    rc, out = build_run("arith_calloc_ok.cp", "--debug")
    report("arith_calloc_ok.cp", rc == 0 and out.strip() == "7",
           f"control run_rc={rc} out={out.strip()!r}")

    ok, rc, out = check(["arith_const_shl31.cp"], ["--strict", "--sanitize=none"], 0)
    rc2, out2 = build_run("arith_const_shl31.cp", "--debug")
    report("arith_const_shl31.cp", ok and rc2 == 0 and out2.strip() == "-2147483648",
           f"gap check_rc={rc} run_rc={rc2} out={out2.strip()!r}")
    ok, rc, out = check(["arith_const_shl30_ok.cp"], ["--strict", "--sanitize=none"], 0)
    rc2, out2 = build_run("arith_const_shl30_ok.cp", "--debug")
    report("arith_const_shl30_ok.cp", ok and rc2 == 0 and out2.strip() == "1073741824",
           f"control check_rc={rc} run_rc={rc2} out={out2.strip()!r}")

    # Optimizer mismatch: -O0 vs -O2.
    rc_d, out_d = build_run("opt_f2i_u64.cp", "--debug")
    rc_r, out_r = build_run("opt_f2i_u64.cp", "--release")
    report("opt_f2i_u64.cp",
           rc_d == 0 and rc_r == 0 and out_d.strip() == "9223372036854775807"
           and out_r.strip() == "9223372036854775808",
           f"gap debug={out_d.strip()!r} release={out_r.strip()!r}")

    # Parser positive controls (the deep-brace timing gap is measured by
    # parse_timeout_probe.py, not pinned here).
    ok, rc, out = check(["parse_balanced_ok.cp"], ["--strict", "--sanitize=none"], 0)
    report("parse_balanced_ok.cp", ok, f"control rc={rc}")
    t0 = time.time()
    ok, rc, out = check(["parse_unbalanced_small.cp"], ["--strict", "--sanitize=none"], 1,
                        want=("[CPLUS-ANALYSIS]",))
    report("parse_unbalanced_small.cp", ok and (time.time() - t0) < 5,
           f"control rc={rc} t={time.time()-t0:.2f}s")

    print(f"\n{len(failures)} failing pins")
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
