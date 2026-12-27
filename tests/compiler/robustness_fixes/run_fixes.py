#!/usr/bin/env python3
"""Regression checks for the CPLU-126 safety fixes.

Run: CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/robustness_fixes/run_fixes.py
"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))


def run(args):
    p = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       text=True, timeout=60)
    return p.returncode, p.stdout + p.stderr


def check(sources, extra, want_rc, want):
    rc, out = run([BIN, "check"] + extra + [os.path.join(HERE, s) for s in sources])
    return rc == want_rc and want in out, rc, out


def main():
    failed = []

    def report(name, ok, detail):
        print(("PASS " if ok else "FAIL ") + name + ": " + detail)
        if not ok:
            failed.append(name)

    for src in ("race_entry_cast.cp", "race_entry_addrof.cp",
                "race_wrapper_spawn.cp", "race_two_hop_wrapper.cp"):
        ok, rc, out = check([src], ["--strict", "--sanitize=none"], 1,
                            "[CPLUS-RACE] DETECTED")
        report(src, ok, f"rc={rc}")

    ok, rc, out = check(["race_wrapper_unresolved.cp"],
                        ["--strict", "--sanitize=none"], 1,
                        "cannot resolve thread entry")
    report("race_wrapper_unresolved.cp", ok, f"rc={rc}")

    rc, out = run([BIN, "check", "--strict", "--sanitize=none",
                   os.path.join(HERE, "race_main_writer_reader.cp")])
    report("race_main_writer_reader.cp",
           rc == 0 and "[CPLUS-RACE] DETECTED" not in out, f"rc={rc}")

    ok, rc, out = check(["race_main_writer_after_spawn.cp"],
                        ["--strict", "--sanitize=none"], 1,
                        "unsynchronized read of shared location 'obj.value'")
    report("race_main_writer_after_spawn.cp", ok, f"rc={rc}")

    rc, out = run([BIN, "check", "--strict", "--sanitize=none",
                   os.path.join(HERE, "race_worker_libc_ok.cp")])
    report("race_worker_libc_ok.cp",
           rc == 0 and "[CPLUS-RACE] DETECTED" not in out, f"rc={rc}")

    ok, rc, out = check(["race_xtu_main.cp", "race_xtu_bump.cp"],
                        ["--strict", "--sanitize=none"], 1,
                        "has no body in this translation unit")
    report("race_xtu strict fail-closed", ok, f"rc={rc}")

    ok, rc, out = check(["race_host_read.cp"],
                        ["--strict", "--sanitize=none"], 1,
                        "unsynchronized read of shared location 'g'")
    report("race_host_read.cp", ok, f"rc={rc}")

    rc, out = run([BIN, "check", "--strict", "--sanitize=none",
                   os.path.join(HERE, "race_host_read_locked_ok.cp")])
    report("race_host_read_locked_ok.cp",
           rc == 0 and "[CPLUS-RACE] DETECTED" not in out, f"rc={rc}")

    rc, out = run([BIN, "check", "--strict", "--sanitize=none",
                   os.path.join(HERE, "xtu_lock_main.cp"),
                   os.path.join(HERE, "xtu_lock_helper.cp")])
    report("xtu_lock safe helper",
           "[CPLUS-RACE] DETECTED" not in out and
           "function 'xtu_lock' called from thread function" not in out,
           f"rc={rc}")

    ok, rc, out = check(["xtu_lock_unsafe.cp", "xtu_lock_helper.cp"],
                        ["--strict", "--sanitize=none"], 1,
                        "unsynchronized write to shared location 'g'")
    report("xtu_lock unsafe control", ok, f"rc={rc}")

    rc, out = run([BIN, "check", "--strict", "--sanitize=none",
                   os.path.join(HERE, "race_single_thread_global_ok.cp")])
    report("race_single_thread_global_ok.cp",
           rc == 0 and "[CPLUS-RACE]" not in out, f"rc={rc}")

    ok, rc, out = check(["race_positive_unlocked.cp"],
                        ["--strict", "--sanitize=none"], 1,
                        "[CPLUS-RACE] DETECTED")
    report("race_positive_unlocked.cp", ok, f"rc={rc}")

    ok, rc, out = check(["xtu_callback_main.cp", "xtu_callback_helper.cp"],
                        ["--sanitize=none"], 1, "use-after-free")
    report("xtu_callback", ok, f"rc={rc}")

    ok, rc, out = check(["xtu_callback_same_tu.cp"], ["--sanitize=none"], 1,
                        "use-after-free")
    report("xtu_callback_same_tu", ok, f"rc={rc}")

    ok, rc, out = check(["xtu_direct_main.cp", "xtu_direct_helper.cp"],
                        ["--sanitize=none"], 1, "use-after-free")
    report("xtu_direct", ok, f"rc={rc}")

    rc, out = run([BIN, "-fsyntax-only", "--strict", "--sanitize=none",
                   os.path.join(HERE, "pthread_create_ignored_ok.cp")])
    report("pthread_create_ignored_ok.cp", rc == 0, f"rc={rc}")

    rc, out = run([BIN, "-fsyntax-only",
                   os.path.join(ROOT, "tests", "compile_fail",
                                "issue_pthread_create_failure_branch_uninit.c")])
    report("pthread failure-path still rejected",
           rc == 1 and "variable 't' is uninitialized" in out, f"rc={rc}")

    print(f"\n{len(failed)} failures")
    return 0 if not failed else 1


if __name__ == "__main__":
    sys.exit(main())
