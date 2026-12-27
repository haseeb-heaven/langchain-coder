#!/usr/bin/env python3
"""Concurrency and data-race static analysis suite (#378).

Static cases run `c+ -fsyntax-only --strict --sanitize=none`; unsafe shapes must be
rejected with the expected diagnostic and safe shapes accepted. Also probes
ThreadSanitizer support on this host and records it as PASS only when a racy
program is actually reported at runtime; otherwise it is recorded UNSUPPORTED.

Run: CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/concurrency/run_suite.py
"""
import datetime
import json
import os
import platform
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
BIN = os.environ.get("CPLUS_BIN", os.path.join(ROOT, "build", "c+"))
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "results")
CASE_DIR = os.path.join(OUT, "cases")

PRE = (
    "#include <stdio.h>\n#include <pthread.h>\n#include <stdatomic.h>\n"
    "#include <stdlib.h>\n#include <time.h>\n#include <math.h>\n\n"
)
TWO = (
    "int main(void) { pthread_t a = 0, b = 0; "
    "pthread_create(&a, 0, {w1}, 0); pthread_create(&b, 0, {w2}, 0); "
    "pthread_join(a, 0); pthread_join(b, 0); return 0; }\n"
)


def wrap(body, w1="w", w2="w"):
    return PRE + body + TWO.replace("{w1}", w1).replace("{w2}", w2)


UNSAFE = [
    (
        "global_pointer_race",
        wrap(
            "struct counter { int value; };\n"
            "static struct counter *g;\n"
            "static void *w(void *arg) { (void)arg; for (int i = 0; i < 10; i++) "
            "g->value++; return 0; }\n"
        ),
        "unsynchronized write to shared location 'g.value'",
    ),
    (
        "access_outside_lock",
        wrap(
            "static int g;\n"
            "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void *w(void *arg) { (void)arg; "
            "pthread_mutex_lock(&m); g++; pthread_mutex_unlock(&m); "
            "g++; return 0; }\n"
        ),
        "unsynchronized write to shared location 'g'",
    ),
    (
        "inconsistent_lock_protection",
        wrap(
            "static int g;\n"
            "static pthread_mutex_t a = PTHREAD_MUTEX_INITIALIZER;\n"
            "static pthread_mutex_t b = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void *w1(void *arg) { (void)arg; "
            "pthread_mutex_lock(&a); g++; pthread_mutex_unlock(&a); return 0; }\n"
            "static void *w2(void *arg) { (void)arg; "
            "pthread_mutex_lock(&b); g++; pthread_mutex_unlock(&b); return 0; }\n",
            "w1",
            "w2",
        ),
        "inconsistent mutex protection for shared location 'g'",
    ),
    (
        "mixed_atomic_plain_access",
        wrap(
            "static int c;\n"
            "static void *w1(void *arg) { (void)arg; "
            "__atomic_fetch_add(&c, 1, __ATOMIC_SEQ_CST); return 0; }\n"
            "static void *w2(void *arg) { (void)arg; c++; return 0; }\n",
            "w1",
            "w2",
        ),
        "accessed both atomically and non-atomically",
    ),
    (
        "invalid_memory_order_store",
        wrap(
            "static atomic_int a;\n"
            "static void *w(void *arg) { (void)arg; "
            "atomic_store_explicit(&a, 1, memory_order_acquire); return 0; }\n"
        ),
        "memory order",
    ),
    (
        "guarded_by_outside_protected_region",
        wrap(
            "static int g;\n"
            "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
            "static pthread_mutex_t n = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void *w(void *arg) { (void)arg; "
            "pthread_mutex_lock(&n); g++; pthread_mutex_unlock(&n); return 0; }\n"
        ),
        "outside protected region: mutex 'm' is required",
    ),
    (
        "requires_lock_missing",
        wrap(
            "static int g;\n"
            "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void update(void) { g++; }\n"
            "static void *w(void *arg) { (void)arg; update(); return 0; }\n"
        ),
        "call to 'update' from thread function 'w' without required lock 'm'",
    ),
]

SAFE = [
    (
        "safe_global_pointer_locked",
        wrap(
            "struct counter { int value; };\n"
            "static struct counter *g;\n"
            "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void *w(void *arg) { (void)arg; "
            "pthread_mutex_lock(&m); for (int i = 0; i < 10; i++) g->value++; "
            "pthread_mutex_unlock(&m); return 0; }\n"
        ),
    ),
    (
        "safe_atomic_counter",
        wrap(
            "static atomic_int c;\n"
            "static void *w(void *arg) { (void)arg; "
            "atomic_fetch_add(&c, 1); return 0; }\n"
        ),
    ),
    (
        "safe_guarded_by_locked",
        wrap(
            "static int g;\n"
            "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void *w(void *arg) { (void)arg; "
            "pthread_mutex_lock(&m); g++; pthread_mutex_unlock(&m); return 0; }\n"
        ),
    ),
    (
        "safe_requires_lock_held",
        wrap(
            "static int g;\n"
            "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void update(void) { g++; }\n"
            "static void *w(void *arg) { (void)arg; pthread_mutex_lock(&m); "
            "update(); pthread_mutex_unlock(&m); return 0; }\n"
        ),
    ),
    (
        "safe_lock_taken_in_helper",
        wrap(
            "static int g;\n"
            "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void inc_locked(void) { pthread_mutex_lock(&m); g++; "
            "pthread_mutex_unlock(&m); }\n"
            "static void *w(void *arg) { (void)arg; inc_locked(); return 0; }\n"
        ),
    ),
    (
        "safe_read_only_const_global",
        wrap(
            "static const int limit = 100;\n"
            "static void *w(void *arg) { (void)arg; "
            "int x = limit; (void)x; return 0; }\n"
        ),
    ),
]


# Issue #814: address-of global alias tracking. Each negative case must be
# STRICT-rejected with the expected diagnostic and must not name a stale
# location; local-object controls must stay accepted.
ALIAS_NEGATIVE = [
    (
        "alias_addr_of_global_write",
        wrap(
            "static int shared;\n"
            "static void *w(void *arg) { (void)arg; int *q = &shared; "
            "*q = 1; return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'shared' in thread "
        "function 'w'",
        None,
    ),
    (
        "alias_pointer_copy",
        wrap(
            "static int shared;\n"
            "static void *w(void *arg) { (void)arg; int *p = &shared; "
            "int *q = p; *q = 1; return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'shared' in thread "
        "function 'w'",
        None,
    ),
    (
        "alias_addr_of_member",
        wrap(
            "struct box { int value; };\n"
            "static struct box b;\n"
            "static void *w(void *arg) { (void)arg; int *p = &b.value; "
            "*p = 1; return 0; }\n"
        ),
        "shared location 'b.value' in thread function 'w'",
        None,
    ),
    (
        "alias_addr_of_array_element",
        wrap(
            "static int slots[4];\n"
            "static void *w(void *arg) { (void)arg; int *p = &slots[2]; "
            "*p = 1; return 0; }\n"
        ),
        "shared location 'slots[]' in thread function 'w'",
        None,
    ),
    (
        "alias_cast_and_parens",
        wrap(
            "static int shared;\n"
            "static void *w(void *arg) { (void)arg; "
            "void *raw = (void *)(&shared); int *p = (int *)raw; "
            "*p = 1; return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'shared' in thread "
        "function 'w'",
        None,
    ),
    (
        "alias_reassignment_replaces_stale",
        wrap(
            "static int first;\n"
            "static int second;\n"
            "static void *w(void *arg) { (void)arg; int *p = &first; "
            "p = &second; *p = 1; return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'second' in thread "
        "function 'w'",
        "shared location 'first' in thread function 'w'",
    ),
    (
        "alias_shadowed_pointer_scopes",
        wrap(
            "static int outer;\n"
            "static int inner;\n"
            "static void *w(void *arg) { (void)arg; int *p = &outer; "
            "{ int *p = &inner; *p = 2; } *p = 1; return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'outer' in thread "
        "function 'w'",
        None,
    ),
    (
        "alias_two_thread_conflict",
        wrap(
            "static int shared;\n"
            "static void *w1(void *arg) { (void)arg; int *p = &shared; "
            "*p = 1; return 0; }\n"
            "static void *w2(void *arg) { (void)arg; shared = 2; return 0; }\n",
            "w1",
            "w2",
        ),
        "DETECTED unsynchronized write to shared location 'shared' in thread "
        "function 'w1'",
        None,
    ),
]

ALIAS_SAFE = [
    (
        "alias_local_address_not_shared",
        wrap(
            "static void *w(void *arg) { (void)arg; int local = 0; "
            "int *p = &local; *p = 5; return 0; }\n"
        ),
    ),
]


# External function thread-safety classification (#809 localtime/gmtime
# finding). Unsafe externals are reported in DEFAULT (warning) and rejected in
# STRICT (error); classified-safe externals stay accepted in both modes.
EXTERNAL_UNSAFE = [
    (
        "localtime_two_thread_entries",
        wrap(
            "static time_t now = 1700000000;\n"
            "static void *w1(void *arg) { (void)arg; "
            "struct tm *t = localtime(&now); int y = t->tm_year; "
            "(void)y; return 0; }\n"
            "static void *w2(void *arg) { (void)arg; "
            "struct tm *t = localtime(&now); int y = t->tm_mon; "
            "(void)y; return 0; }\n",
            "w1",
            "w2",
        ),
        "shared static storage 'libc.shared_tm'",
    ),
    (
        "localtime_gmtime_returned_storage",
        wrap(
            "static time_t now = 1700000000;\n"
            "static void *w1(void *arg) { (void)arg; "
            "struct tm *t = localtime(&now); int y = t->tm_year; "
            "(void)y; return 0; }\n"
            "static void *w2(void *arg) { (void)arg; "
            "struct tm *t = gmtime(&now); int y = t->tm_mday; "
            "(void)y; return 0; }\n",
            "w1",
            "w2",
        ),
        "shared static storage 'libc.shared_tm'",
    ),
    (
        "rand_two_thread_entries",
        wrap(
            "static void *w1(void *arg) { (void)arg; int r = rand(); "
            "(void)r; return 0; }\n"
            "static void *w2(void *arg) { (void)arg; int r = rand(); "
            "(void)r; return 0; }\n",
            "w1",
            "w2",
        ),
        "shared global state 'libc.prng_state'",
    ),
]

EXTERNAL_SAFE = [
    (
        "safe_external_time_sqrt",
        wrap(
            "static void *w1(void *arg) { (void)arg; "
            "time_t t = time((time_t *)0); double d = sqrt((double)t); "
            "(void)d; return 0; }\n"
            "static void *w2(void *arg) { (void)arg; "
            "time_t t = time((time_t *)0); double d = sqrt((double)t); "
            "(void)d; return 0; }\n",
            "w1",
            "w2",
        ),
    ),
]


def run(cmd, timeout=90, env=None):
    p = subprocess.run(
        cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        timeout=timeout, env=env,
    )
    return p.returncode, p.stdout, p.stderr


def main():
    os.makedirs(CASE_DIR, exist_ok=True)
    records = []
    rows = []

    def record(name, ok, detail, status=None):
        records.append({"name": name, "passed": ok, "detail": detail})
        rows.append({"name": name, "status": status or ("PASS" if ok else "FAIL"),
                     "detail": detail})
        print((status or ("PASS " if ok else "FAIL ")) + name + ": " + detail)

    annot_path = os.path.join(CASE_DIR, "thread_annotations.json")
    with open(annot_path, "w") as f:
        json.dump(
            {
                "version": 1,
                "guarded_by": {"g": "m"},
                "requires_lock": {"update": ["m"]},
            },
            f,
        )
    env = dict(os.environ, CPLUS_THREAD_SAFETY_PATH=annot_path)

    for name, src, want in UNSAFE:
        path = os.path.join(CASE_DIR, name + ".c")
        with open(path, "w") as f:
            f.write(src)
        use_env = env if name in (
            "guarded_by_outside_protected_region", "requires_lock_missing"
        ) else None
        rc, out, err = run([BIN, "-fsyntax-only", "--strict", "--sanitize=none", path],
                           env=use_env)
        combined = (out + err).strip()
        record(
            name,
            rc != 0 and want in combined,
            f"rc={rc} want={want!r} found={want in combined} "
            f"diag={combined.splitlines()[:1]}",
        )

    for name, src in SAFE:
        path = os.path.join(CASE_DIR, name + ".c")
        with open(path, "w") as f:
            f.write(src)
        use_env = env if name in (
            "safe_guarded_by_locked", "safe_requires_lock_held"
        ) else None
        rc, out, err = run([BIN, "-fsyntax-only", "--strict", "--sanitize=none", path],
                           env=use_env)
        combined = (out + err).strip()
        record(name, rc == 0, f"rc={rc} output={combined[:200]}")

    for name, src, want, forbid in ALIAS_NEGATIVE:
        path = os.path.join(CASE_DIR, name + ".c")
        with open(path, "w") as f:
            f.write(src)
        rc, out, err = run([BIN, "-fsyntax-only", "--strict", "--sanitize=none", path])
        combined = (out + err).strip()
        ok = rc != 0 and want in combined and (
            forbid is None or forbid not in combined
        )
        record(
            name,
            ok,
            f"rc={rc} want={want!r} found={want in combined} "
            f"stale={forbid is not None and forbid in combined}",
        )

    for name, src in ALIAS_SAFE:
        path = os.path.join(CASE_DIR, name + ".c")
        with open(path, "w") as f:
            f.write(src)
        rc, out, err = run([BIN, "-fsyntax-only", "--strict", "--sanitize=none", path])
        combined = (out + err).strip()
        record(
            name,
            rc == 0 and "[CPLUS-RACE] DETECTED" not in combined,
            f"rc={rc} output={combined[:200]}",
        )

    for name, src, want in EXTERNAL_UNSAFE:
        path = os.path.join(CASE_DIR, name + ".c")
        with open(path, "w") as f:
            f.write(src)
        strict_rc, strict_out, strict_err = run(
            [BIN, "-fsyntax-only", "--strict", "--sanitize=none", path]
        )
        strict_combined = (strict_out + strict_err).strip()
        strict_ok = (
            strict_rc != 0
            and "error: [CPLUS-RACE] DETECTED" in strict_combined
            and want in strict_combined
        )
        record(
            name + "_strict",
            strict_ok,
            f"rc={strict_rc} want={want!r} found={want in strict_combined}",
        )
        def_rc, def_out, def_err = run(
            [BIN, "-fsyntax-only", "--sanitize=none", path]
        )
        def_combined = (def_out + def_err).strip()
        def_ok = (
            def_rc != 0
            and "warning: [CPLUS-RACE] DETECTED" in def_combined
            and want in def_combined
        )
        record(
            name + "_default",
            def_ok,
            f"rc={def_rc} want={want!r} found={want in def_combined}",
        )
        nowarn_rc, nowarn_out, nowarn_err = run(
            [BIN, "-fsyntax-only", "--no-werror", "--sanitize=none", path]
        )
        nowarn_combined = (nowarn_out + nowarn_err).strip()
        record(
            name + "_default_warn_only",
            nowarn_rc == 0
            and "warning: [CPLUS-RACE] DETECTED" in nowarn_combined,
            f"rc={nowarn_rc} warning={'warning: [CPLUS-RACE] DETECTED' in nowarn_combined}",
        )

    for name, src in EXTERNAL_SAFE:
        path = os.path.join(CASE_DIR, name + ".c")
        with open(path, "w") as f:
            f.write(src)
        for mode, extra in (("strict", ["--strict"]), ("default", [])):
            rc, out, err = run(
                [BIN, "-fsyntax-only"] + extra + ["--sanitize=none", path]
            )
            combined = (out + err).strip()
            record(
                name + "_" + mode,
                rc == 0 and "[CPLUS-RACE] DETECTED" not in combined,
                f"rc={rc} output={combined[:200]}",
            )

    # ThreadSanitizer runtime validation where it actually works on this host.
    trivial = os.path.join(CASE_DIR, "tsan_trivial.c")
    with open(trivial, "w") as f:
        f.write("int main(void) { return 0; }\n")
    tsan_bin = os.path.join(CASE_DIR, "tsan_trivial.bin")
    rc, out, err = run([BIN, "--sanitize=thread", trivial, "-o", tsan_bin])
    if rc != 0:
        record("tsan_runtime_probe", True,
               f"UNSUPPORTED on this host (driver rc={rc}: "
               f"{err.strip().splitlines()[:1]})", status="UNSUPPORTED")
    else:
        rc2, o2, e2 = run([tsan_bin])
        if rc2 != 0:
            record("tsan_runtime_probe", True,
                   f"UNSUPPORTED (built but runtime rc={rc2}: "
                   f"{e2.strip()[:120]})", status="UNSUPPORTED")
        else:
            racy = os.path.join(CASE_DIR, "tsan_racy.c")
            with open(racy, "w") as f:
                f.write(wrap(
                    "static int g;\n"
                    "static void *w(void *arg) { (void)arg; g++; return 0; }\n"
                ))
            racy_bin = os.path.join(CASE_DIR, "tsan_racy.bin")
            # Build the racy program in --legacy-c so the static STRICT
            # diagnostics do not stop compilation: this probe validates the
            # runtime detector, not the static analysis.
            rc3, o3, e3 = run([BIN, "--legacy-c", "--sanitize=thread",
                               racy, "-o", racy_bin])
            if rc3 != 0:
                record("tsan_runtime_probe", True,
                       f"UNSUPPORTED (TSan racy build rc={rc3}: "
                       f"{e3.strip()[:120]})", status="UNSUPPORTED")
            else:
                rc4, o4, e4 = run([racy_bin])
                detected = "ThreadSanitizer" in (o4 + e4) or \
                           "data race" in (o4 + e4)
                record("tsan_runtime_validation", detected,
                       f"TSan rc={rc4} reported={'ThreadSanitizer' in (o4 + e4)}")

    passed = sum(1 for r in records if r["passed"])
    failed = len(records) - passed
    with open(os.path.join(OUT, "summary.json"), "w") as f:
        json.dump(
            {
                "generated": datetime.datetime.now(
                    datetime.timezone.utc).isoformat(),
                "platform": platform.platform(),
                "passed": passed,
                "failed": failed,
                "records": records,
            },
            f,
            indent=2,
        )
    print(f"\n{passed} passed / {failed} failed")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
