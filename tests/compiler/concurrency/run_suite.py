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
    # Issue #886: two pthread_create calls handing the same pointer object to
    # two threads must still be rejected.
    # Issue #938: the shared-counter equivalent of a _Thread_local counter
    # must still be rejected.
    (
        "issue938_shared_counter_race",
        wrap(
            "static int counter = 0;\n"
            "static void *w(void *arg) { (void)arg; "
            "for (int i = 0; i < 100; i++) counter++; return 0; }\n"
        ),
        "unsynchronized write to shared location 'counter'",
    ),
    (
        "shared_arg_two_threads",
        "#include <pthread.h>\n"
        "static void *worker(void *p) { *(int *)p = 42; return p; }\n"
        "int main(void) {\n"
        "  pthread_t t1, t2; int value = 0; int *slot = &value;\n"
        "  pthread_create(&t1, 0, worker, slot);\n"
        "  pthread_create(&t2, 0, worker, slot);\n"
        "  pthread_join(t1, 0); pthread_join(t2, 0); return 0;\n"
        "}\n",
        "unsynchronized shared state passed to multiple threads: 'slot'",
    ),
]

SAFE = [
    # Issue #886: one pthread_create call is one create call, no matter how
    # many fixpoint rounds the collector runs.
    (
        "safe_single_thread_shared_pointer",
        "#include <stdio.h>\n"
        "#include <pthread.h>\n"
        "static void *worker(void *p) { *(int *)p = 42; return p; }\n"
        "int main(void) {\n"
        "  pthread_t t; int value = 0; int *slot = &value;\n"
        "  pthread_create(&t, 0, worker, slot);\n"
        "  pthread_join(t, 0); printf(\"%d\\n\", value); return 0;\n"
        "}\n",
    ),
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
    # Issue #938: each thread owns its own copy of a _Thread_local counter.
    (
        "issue938_thread_local_counter",
        wrap(
            "static _Thread_local int counter = 0;\n"
            "static void *w(void *arg) { (void)arg; "
            "for (int i = 0; i < 100; i++) counter++; return 0; }\n"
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


# Issue #809: call-chain, pointer/aggregate aliasing, entry resolution,
# synchronisation and fail-closed coverage.
GAP_STRICT_REJECT = [
    (
        "helper_param_shared_write",
        wrap(
            "static int shared;\n"
            "static void bump(int *p) { *p = 1; }\n"
            "static void *w(void *arg) { (void)arg; bump(&shared); return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'shared' in thread "
        "function 'w'",
        None,
    ),
    (
        "two_hop_helper_shared_write",
        wrap(
            "static int g;\n"
            "static void h2(void) { g++; }\n"
            "static void h1(void) { h2(); }\n"
            "static void *w(void *arg) { (void)arg; h1(); return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'g' in thread "
        "function 'w'",
        None,
    ),
    (
        "global_pointer_initializer_alias",
        wrap(
            "static int target;\n"
            "static int *gp = &target;\n"
            "static void *w(void *arg) { (void)arg; *gp = 1; return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'target' in thread "
        "function 'w'",
        "shared location 'gp'",
    ),
    (
        "global_struct_pointer_helper_alias",
        wrap(
            "struct S { int x; };\n"
            "static struct S obj;\n"
            "static struct S *g = &obj;\n"
            "static void bump(struct S *p) { p->x = 1; }\n"
            "static void *w(void *arg) { (void)arg; bump(g); return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'obj.x' in thread "
        "function 'w'",
        "shared location 'g.x'",
    ),
    (
        "struct_pointer_member_alias",
        wrap(
            "struct holder { int *p; };\n"
            "static int target;\n"
            "static struct holder h = { &target };\n"
            "static void *w(void *arg) { (void)arg; *h.p = 1; return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'target' in thread "
        "function 'w'",
        "shared location 'h.p'",
    ),
    (
        "struct_pointer_member_designated_alias",
        wrap(
            "struct holder { int *p; };\n"
            "static int target;\n"
            "static struct holder h = { .p = &target };\n"
            "static void *w(void *arg) { (void)arg; *h.p = 1; return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'target' in thread "
        "function 'w'",
        "shared location 'h.p'",
    ),
    (
        "pointer_to_pointer_alias",
        wrap(
            "static int target;\n"
            "static int *gp = &target;\n"
            "static void *w(void *arg) { (void)arg; int **pp = &gp; "
            "**pp = 1; return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'target' in thread "
        "function 'w'",
        "shared location 'gp'",
    ),
    (
        "thread_arg_pointer_to_global",
        PRE
        + "static int g;\n"
        "static void *w(void *arg) { int *q = (int *)arg; *q = 1; return 0; }\n"
        "int main(void) { pthread_t a = 0, b = 0; "
        "pthread_create(&a, 0, w, &g); pthread_create(&b, 0, w, &g); "
        "pthread_join(a, 0); pthread_join(b, 0); return 0; }\n",
        "DETECTED unsynchronized write to shared location 'g' in thread "
        "function 'w'",
        None,
    ),
    (
        "recursive_helper_shared_write",
        wrap(
            "static int g;\n"
            "static void rec(int n) { if (n > 0) rec(n - 1); else g++; }\n"
            "static void *w(void *arg) { (void)arg; rec(3); return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'g' in thread "
        "function 'w'",
        None,
    ),
    (
        "trylock_failure_unprotected",
        wrap(
            "static int g;\n"
            "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void *w(void *arg) { (void)arg; "
            "if (pthread_mutex_trylock(&m) != 0) { g++; } "
            "else { pthread_mutex_unlock(&m); } return 0; }\n"
        ),
        "DETECTED unsynchronized write to shared location 'g' in thread "
        "function 'w'",
        None,
    ),
    (
        "function_pointer_entry_variable",
        PRE
        + "static int g;\n"
        "static void *w(void *arg) { (void)arg; g++; return 0; }\n"
        "int main(void) { pthread_t a = 0, b = 0; "
        "void *(*fn)(void *) = w; pthread_create(&a, 0, fn, 0); "
        "pthread_create(&b, 0, fn, 0); pthread_join(a, 0); "
        "pthread_join(b, 0); return 0; }\n",
        "DETECTED unsynchronized write to shared location 'g' in thread "
        "function 'w'",
        None,
    ),
    (
        "function_pointer_entry_parameter",
        PRE
        + "static int g;\n"
        "static void *w(void *arg) { (void)arg; g++; return 0; }\n"
        "static void spawn(void *(*fn)(void *)) { pthread_t a = 0, b = 0; "
        "pthread_create(&a, 0, fn, 0); pthread_create(&b, 0, fn, 0); "
        "pthread_join(a, 0); pthread_join(b, 0); }\n"
        "int main(void) { spawn(w); return 0; }\n",
        "DETECTED unsynchronized write to shared location 'g' in thread "
        "function 'w'",
        None,
    ),
]

GAP_STRICT_ACCEPT = [
    (
        "safe_locked_addr_of_alias",
        wrap(
            "static int g;\n"
            "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void *w(void *arg) { (void)arg; int *p = &g; "
            "pthread_mutex_lock(&m); *p = 1; pthread_mutex_unlock(&m); "
            "return 0; }\n"
        ),
    ),
    (
        "nested_helper_lock_protects",
        wrap(
            "static int g;\n"
            "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void inner(void) { g++; }\n"
            "static void middle(void) { pthread_mutex_lock(&m); inner(); "
            "pthread_mutex_unlock(&m); }\n"
            "static void *w(void *arg) { (void)arg; middle(); return 0; }\n"
        ),
    ),
    (
        "condvar_handoff_control",
        PRE
        + "static int g;\n"
        "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
        "static pthread_cond_t c = PTHREAD_COND_INITIALIZER;\n"
        "static void *w1(void *arg) { (void)arg; pthread_mutex_lock(&m); "
        "g = 1; pthread_cond_signal(&c); pthread_mutex_unlock(&m); "
        "return 0; }\n"
        "static void *w2(void *arg) { (void)arg; pthread_mutex_lock(&m); "
        "pthread_cond_wait(&c, &m); int x = g; (void)x; "
        "pthread_mutex_unlock(&m); return 0; }\n"
        "int main(void) { pthread_t a = 0, b = 0; "
        "pthread_create(&a, 0, w1, 0); pthread_create(&b, 0, w2, 0); "
        "pthread_join(a, 0); pthread_join(b, 0); return 0; }\n",
    ),
]

GAP_NO_RACE_DETECTED = [
    (
        "trylock_success_locked_control",
        wrap(
            "static int g;\n"
            "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void *w(void *arg) { (void)arg; "
            "if (pthread_mutex_trylock(&m) == 0) { g++; "
            "pthread_mutex_unlock(&m); } return 0; }\n"
        ),
    ),
    (
        "trylock_negated_success_locked_control",
        wrap(
            "static int g;\n"
            "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void *w(void *arg) { (void)arg; "
            "if (!pthread_mutex_trylock(&m)) { g++; "
            "pthread_mutex_unlock(&m); } return 0; }\n"
        ),
    ),
    (
        "locked_addr_of_alias_control",
        wrap(
            "static int g;\n"
            "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
            "static void *w(void *arg) { (void)arg; int *p = &g; "
            "pthread_mutex_lock(&m); *p = 1; pthread_mutex_unlock(&m); "
            "return 0; }\n"
        ),
    ),
]

# Cases that must fail closed in STRICT while DEFAULT records a
# NOT ESTABLISHED note and accepts.
GAP_MODE_CASES = [
    (
        "indirect_call_fnptr_thread",
        wrap(
            "static int shared;\n"
            "static void bump(void) { shared++; }\n"
            "static void *w(void *arg) { (void)arg; "
            "void (*fp)(void) = bump; fp(); return 0; }\n"
        ),
        "NOT ESTABLISHED: indirect call in thread function 'w'",
        "indirect call in thread function 'w'",
    ),
    (
        "host_unknown_external_live",
        PRE
        + "extern void external_step(void);\n"
        "static void *w(void *arg) { (void)arg; return 0; }\n"
        "int main(void) { pthread_t t = 0; pthread_create(&t, 0, w, 0); "
        "external_step(); pthread_join(t, 0); return 0; }\n",
        "NOT ESTABLISHED: external call 'external_step' in host function 'main'",
        "called from host function 'main'",
    ),
    (
        "thread_entry_no_body",
        PRE
        + "extern void *ext_entry(void *arg);\n"
        "int main(void) { pthread_t t = 0; pthread_create(&t, 0, ext_entry, 0); "
        "pthread_join(t, 0); return 0; }\n",
        "NOT ESTABLISHED: thread entry 'ext_entry' has no body",
        "thread entry 'ext_entry' has no body",
    ),
]


# Scan wave 3 defects (#922-#926): valid atomic RMW memory orders, balanced
# try-lock, the stdlib RAII guard, per-thread array slots, and two local
# pointer copies of one global. The first four were false rejections and must
# be accepted in DEFAULT and STRICT; the pointer-copy race was a soundness
# hole and must be rejected.
WAVE3_SAFE = [
    (
        # #922: acquire/acq_rel are valid on atomic RMW operations.
        "atomic_rmw_valid_orders",
        "#include <pthread.h>\n"
        "#include <stdatomic.h>\n"
        "static atomic_int n;\n"
        "static void *w(void *arg) {\n"
        "  int expected = 1;\n"
        "  (void)arg;\n"
        "  atomic_fetch_add_explicit(&n, 1, memory_order_acquire);\n"
        "  atomic_compare_exchange_strong_explicit(&n, &expected, 2,\n"
        "                                          memory_order_acq_rel,\n"
        "                                          memory_order_acquire);\n"
        "  atomic_exchange_explicit(&n, 3, memory_order_acq_rel);\n"
        "  return 0;\n"
        "}\n"
        "int main(void) { pthread_t t = 0; pthread_create(&t, 0, w, 0); "
        "pthread_join(t, 0); return 0; }\n",
    ),
    (
        # #923: a try-lock that succeeds is balanced by its unlock.
        "trylock_balanced_unlock",
        "#include <pthread.h>\n"
        "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
        "int main(void) {\n"
        "  if (pthread_mutex_trylock(&m) == 0) { pthread_mutex_unlock(&m); }\n"
        "  return 0;\n"
        "}\n",
    ),
    (
        # #924: the stdlib guard is a real mutex scope.
        "stdlib_guard_mutex_control",
        "#include \"stdlib/thread.hp\"\n"
        "static mutex g_m;\n"
        "static long g_counter;\n"
        "static void *worker(void *arg) {\n"
        "  int i;\n"
        "  (void)arg;\n"
        "  for (i = 0; i < 100; ++i) {\n"
        "    guard g = guard(&g_m);\n"
        "    g_counter++;\n"
        "  }\n"
        "  return &g_counter;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t a;\n"
        "  pthread_t b;\n"
        "  g_m = mutex();\n"
        "  g_counter = 0;\n"
        "  pthread_create(&a, NULL, worker, NULL);\n"
        "  pthread_create(&b, NULL, worker, NULL);\n"
        "  pthread_join(a, NULL);\n"
        "  pthread_join(b, NULL);\n"
        "  return g_counter == 200 ? 0 : 1;\n"
        "}\n",
    ),
    (
        # #925: each spawned thread receives its own array slot.
        "slots_per_thread_array",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static struct slot slots[4];\n"
        "static void *worker(void *arg) {\n"
        "  struct slot *s = (struct slot *)arg;\n"
        "  s->value = 7;\n"
        "  return 0;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t t[4];\n"
        "  int i, sum = 0;\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_create(&t[i], 0, worker, &slots[i]);\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_join(t[i], 0);\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    sum += slots[i].value;\n"
        "  return sum == 28 ? 0 : 1;\n"
        "}\n",
    ),
    (
        # #925 control: s[0] on the slot pointer denotes the same element.
        "slots_zero_subscript_control",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static struct slot slots[4];\n"
        "static void *worker(void *arg) {\n"
        "  struct slot *s = (struct slot *)arg;\n"
        "  s[0].value = 7;\n"
        "  return 0;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t t[4];\n"
        "  int i;\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_create(&t[i], 0, worker, &slots[i]);\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_join(t[i], 0);\n"
        "  return slots[0].value;\n"
        "}\n",
    ),
    (
        # #945: a per-thread slot handed through a local pointer copy.
        "slots_local_pointer_control",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static struct slot slots[4];\n"
        "static void *worker(void *arg) {\n"
        "  struct slot *s = (struct slot *)arg;\n"
        "  s->value = 7;\n"
        "  return 0;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t t[4];\n"
        "  int i;\n"
        "  for (i = 0; i < 4; ++i) {\n"
        "    struct slot *sp = &slots[i];\n"
        "    pthread_create(&t[i], 0, worker, sp);\n"
        "  }\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_join(t[i], 0);\n"
        "  return slots[0].value;\n"
        "}\n",
    ),
    (
        # #945: a per-thread slot member handed as `&slots[i].value`.
        "slots_member_pointer_control",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static struct slot slots[4];\n"
        "static void *worker(void *arg) {\n"
        "  int *p = (int *)arg;\n"
        "  *p = 7;\n"
        "  return 0;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t t[4];\n"
        "  int i;\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_create(&t[i], 0, worker, &slots[i].value);\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_join(t[i], 0);\n"
        "  return slots[0].value;\n"
        "}\n",
    ),
    (
        # #945 control: a single-threaded launcher helper called from main.
        "slots_main_helper_launcher_control",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static struct slot slots[4];\n"
        "static void *worker(void *arg) {\n"
        "  struct slot *s = (struct slot *)arg;\n"
        "  s->value = 7;\n"
        "  return 0;\n"
        "}\n"
        "static void start_all(void) {\n"
        "  pthread_t t[4];\n"
        "  int i;\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_create(&t[i], 0, worker, &slots[i]);\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_join(t[i], 0);\n"
        "}\n"
        "int main(void) { start_all(); return slots[0].value; }\n",
    ),
    (
        # #964/#965 control: a host-local slot array with one launcher site
        # and no live host access stays accepted.
        "slots_local_array_control",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static void *worker(void *arg) {\n"
        "  struct slot *s = (struct slot *)arg;\n"
        "  s[0].value = 7;\n"
        "  return 0;\n"
        "}\n"
        "int main(void) {\n"
        "  struct slot slots[4] = {{0}};\n"
        "  pthread_t t[4];\n"
        "  int i;\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_create(&t[i], 0, worker, &slots[i]);\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_join(t[i], 0);\n"
        "  return slots[0].value;\n"
        "}\n",
    ),
    (
        # #964/#965 review control: a single spawn outside any loop handing
        # out one constant element gets that element privately.
        "slots_single_spawn_constant",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static void *w(void *arg) {\n"
        "  struct slot *s = (struct slot *)arg;\n"
        "  s[0].value = 7;\n"
        "  return 0;\n"
        "}\n"
        "int main(void) {\n"
        "  struct slot slots[4] = {{0}};\n"
        "  pthread_t t;\n"
        "  pthread_create(&t, 0, w, &slots[0]);\n"
        "  pthread_join(t, 0);\n"
        "  return slots[0].value;\n"
        "}\n",
    ),
    (
        # #964/#965 review control: a while loop with a counted induction
        # variable hands out distinct elements.
        "slots_while_loop_control",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static struct slot slots[4];\n"
        "static void *w(void *arg) {\n"
        "  struct slot *s = (struct slot *)arg;\n"
        "  s->value = 7;\n"
        "  return 0;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t t[4];\n"
        "  int i = 0;\n"
        "  while (i < 4) {\n"
        "    pthread_create(&t[i], 0, w, &slots[i]);\n"
        "    i++;\n"
        "  }\n"
        "  for (int j = 0; j < 4; ++j)\n"
        "    pthread_join(t[j], 0);\n"
        "  return slots[0].value;\n"
        "}\n",
    ),
]

WAVE3_UNSAFE = [
    (
        # #922 guard: an RMW may not use consume ordering.
        "atomic_rmw_consume_rejected",
        "#include <pthread.h>\n"
        "#include <stdatomic.h>\n"
        "static atomic_int n;\n"
        "static void *w(void *arg) {\n"
        "  (void)arg;\n"
        "  atomic_fetch_add_explicit(&n, 1, memory_order_consume);\n"
        "  return 0;\n"
        "}\n"
        "int main(void) { pthread_t t = 0; pthread_create(&t, 0, w, 0); "
        "pthread_join(t, 0); return 0; }\n",
        "cannot have consume semantics",
    ),
    (
        # #923 guard: an unlock with no lock at all is still rejected.
        "trylock_unmatched_unlock",
        "#include <pthread.h>\n"
        "static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;\n"
        "int main(void) { pthread_mutex_unlock(&m); return 0; }\n",
        "unlocked without a matching lock",
    ),
    (
        # #924 guard: a write outside the guard scope is still a race.
        "guard_unprotected_write",
        "#include \"stdlib/thread.hp\"\n"
        "static mutex g_m;\n"
        "static long g_counter;\n"
        "static long g_bad;\n"
        "static void *worker(void *arg) {\n"
        "  int i;\n"
        "  (void)arg;\n"
        "  for (i = 0; i < 10; ++i) {\n"
        "    {\n"
        "      guard g = guard(&g_m);\n"
        "      g_counter++;\n"
        "    }\n"
        "    g_bad++;\n"
        "  }\n"
        "  return &g_counter;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t a;\n"
        "  g_m = mutex();\n"
        "  g_counter = 0;\n"
        "  g_bad = 0;\n"
        "  pthread_create(&a, NULL, worker, NULL);\n"
        "  pthread_join(a, NULL);\n"
        "  return (int)(g_counter + g_bad);\n"
        "}\n",
        "DETECTED unsynchronized write to shared location 'g_bad'",
    ),
    (
        # #925 guard: every thread handed the same element is still a race.
        "slots_shared_same_element",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static struct slot slots[4];\n"
        "static void *worker(void *arg) {\n"
        "  struct slot *s = (struct slot *)arg;\n"
        "  s->value = 7;\n"
        "  return 0;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t t[4];\n"
        "  int i;\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_create(&t[i], 0, worker, &slots[0]);\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_join(t[i], 0);\n"
        "  return slots[0].value;\n"
        "}\n",
        "DETECTED unsynchronized write to shared location 'slots[].value'",
    ),
    (
        # #925 soundness: a non-injective index in the spawn loop reuses elements.
        "slots_non_injective_index",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static struct slot slots[4];\n"
        "static void *worker(void *arg) {\n"
        "  struct slot *s = (struct slot *)arg;\n"
        "  s->value = 7;\n"
        "  return 0;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t t[4];\n"
        "  int i;\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_create(&t[i], 0, worker, &slots[i % 2]);\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_join(t[i], 0);\n"
        "  return 0;\n"
        "}\n",
        "DETECTED unsynchronized write to shared location 'slots[i%2].value'",
    ),
    (
        # #925 soundness: a host write to a slot between spawn and join races.
        "slots_host_write_during_thread",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static struct slot slots[4];\n"
        "static void *worker(void *arg) {\n"
        "  struct slot *s = (struct slot *)arg;\n"
        "  s->value = 7;\n"
        "  return 0;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t t[4];\n"
        "  int i, sum = 0;\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_create(&t[i], 0, worker, &slots[i]);\n"
        "  slots[0].value = 9;\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_join(t[i], 0);\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    sum += slots[i].value;\n"
        "  return sum;\n"
        "}\n",
        "DETECTED unsynchronized write to shared location 'slots[i].value'",
    ),
    (
        # #925 soundness: a live host write on the same slot expression races.
        "slots_host_write_same_index",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static struct slot slots[4];\n"
        "static void *worker(void *arg) {\n"
        "  struct slot *s = (struct slot *)arg;\n"
        "  s->value = 7;\n"
        "  return 0;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t t[4];\n"
        "  int i;\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_create(&t[i], 0, worker, &slots[i]);\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    slots[i].value = 9;\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_join(t[i], 0);\n"
        "  return 0;\n"
        "}\n",
        "DETECTED unsynchronized write to shared location 'slots[i].value'",
    ),
    (
        # #925 soundness: indexing past the slot reaches a neighbouring element.
        "slots_neighbour_element",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static struct slot slots[4];\n"
        "static void *worker(void *arg) {\n"
        "  struct slot *s = (struct slot *)arg;\n"
        "  s->value = 7;\n"
        "  s[1].value = 8;\n"
        "  return 0;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t t[4];\n"
        "  int i;\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_create(&t[i], 0, worker, &slots[i]);\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_join(t[i], 0);\n"
        "  return 0;\n"
        "}\n",
        "DETECTED unsynchronized write to shared location 'slots[i][1].value'",
    ),
    (
        # #946: one spawn site running on two launcher threads races its slots.
        "slots_concurrent_launchers",
        "#include <pthread.h>\n"
        "struct slot { int value; };\n"
        "static struct slot slots[4];\n"
        "static void *worker(void *arg) {\n"
        "  struct slot *s = (struct slot *)arg;\n"
        "  s->value = 7;\n"
        "  return 0;\n"
        "}\n"
        "static void *launcher(void *arg) {\n"
        "  pthread_t t[4];\n"
        "  int i;\n"
        "  (void)arg;\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_create(&t[i], 0, worker, &slots[i]);\n"
        "  for (i = 0; i < 4; ++i)\n"
        "    pthread_join(t[i], 0);\n"
        "  return 0;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t a, b;\n"
        "  pthread_create(&a, 0, launcher, 0);\n"
        "  pthread_create(&b, 0, launcher, 0);\n"
        "  pthread_join(a, 0);\n"
        "  pthread_join(b, 0);\n"
        "  return 0;\n"
        "}\n",
        "DETECTED unsynchronized write to shared location 'slots[i].value'",
    ),
    (
        # #926: two local pointer copies of one global reach the same storage.
        "race_local_ptr_arg_copies",
        "#include <pthread.h>\n"
        "static int g;\n"
        "static void *worker(void *arg) {\n"
        "  int *p = (int *)arg;\n"
        "  *p = 1;\n"
        "  return &g;\n"
        "}\n"
        "int main(void) {\n"
        "  pthread_t a, b;\n"
        "  int *q1 = &g;\n"
        "  int *q2 = &g;\n"
        "  pthread_create(&a, 0, worker, q1);\n"
        "  pthread_create(&b, 0, worker, q2);\n"
        "  pthread_join(a, 0);\n"
        "  pthread_join(b, 0);\n"
        "  return g;\n"
        "}\n",
        "DETECTED unsynchronized write to shared location 'g'",
    ),
    (
        # #964: two worker entries in one loop share the same slot element.
        "slots_two_worker_entries",
        "#include <pthread.h>\n"
        "static void *w1(void *arg) { int *s = arg; s[0]++; return 0; }\n"
        "static void *w2(void *arg) { int *s = arg; s[0]++; return 0; }\n"
        "int main(void) {\n"
        "  int slots[4] = {0};\n"
        "  pthread_t t1[4], t2[4];\n"
        "  for (int i = 0; i < 4; i++) {\n"
        "    pthread_create(&t1[i], 0, w1, &slots[i]);\n"
        "    pthread_create(&t2[i], 0, w2, &slots[i]);\n"
        "  }\n"
        "  for (int i = 0; i < 4; i++) { pthread_join(t1[i], 0); "
        "pthread_join(t2[i], 0); }\n"
        "  return slots[0];\n"
        "}\n",
        "DETECTED unsynchronized write to shared location 'slots[i]' in "
        "thread function 'w1'",
    ),
    (
        # #965: a host write through a pointer alias to a slot array races.
        "slots_host_alias_write",
        "#include <pthread.h>\n"
        "static void *w(void *arg) { int *s = arg; s[0]++; return 0; }\n"
        "int main(void) {\n"
        "  int slots[4] = {0};\n"
        "  int *alias = slots;\n"
        "  pthread_t t[4];\n"
        "  for (int i = 0; i < 4; i++) "
        "pthread_create(&t[i], 0, w, &slots[i]);\n"
        "  alias[0] = 99;\n"
        "  for (int i = 0; i < 4; i++) pthread_join(t[i], 0);\n"
        "  return slots[0];\n"
        "}\n",
        "DETECTED unsynchronized write to shared location 'slots[i]' in "
        "thread function 'w'",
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

    for name, src, want, forbid in GAP_STRICT_REJECT:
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

    for name, src in GAP_STRICT_ACCEPT:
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

    for name, src in GAP_NO_RACE_DETECTED:
        path = os.path.join(CASE_DIR, name + ".c")
        with open(path, "w") as f:
            f.write(src)
        rc, out, err = run([BIN, "-fsyntax-only", "--strict", "--sanitize=none", path])
        combined = (out + err).strip()
        record(
            name,
            "[CPLUS-RACE] DETECTED" not in combined,
            f"rc={rc} output={combined[:200]}",
        )

    for name, src, default_want, strict_want in GAP_MODE_CASES:
        path = os.path.join(CASE_DIR, name + ".c")
        with open(path, "w") as f:
            f.write(src)
        def_rc, def_out, def_err = run(
            [BIN, "-fsyntax-only", "--sanitize=none", path]
        )
        def_combined = (def_out + def_err).strip()
        record(
            name + "_default",
            def_rc == 0
            and default_want in def_combined
            and "[CPLUS-RACE] DETECTED" not in def_combined,
            f"rc={def_rc} want={default_want!r} "
            f"found={default_want in def_combined}",
        )
        strict_rc, strict_out, strict_err = run(
            [BIN, "-fsyntax-only", "--strict", "--sanitize=none", path]
        )
        strict_combined = (strict_out + strict_err).strip()
        record(
            name + "_strict",
            strict_rc != 0
            and "error: [CPLUS-RACE]" in strict_combined
            and strict_want in strict_combined
            and "[CPLUS-RACE] DETECTED" not in strict_combined,
            f"rc={strict_rc} want={strict_want!r} "
            f"found={strict_want in strict_combined}",
        )

    # Scan wave 3 (#922-#926): valid shapes accepted in both modes, real
    # races still rejected in STRICT.
    for name, src in WAVE3_SAFE:
        path = os.path.join(CASE_DIR, name + ".c")
        with open(path, "w") as f:
            f.write(src)
        for mode, extra in (("default", []), ("strict", ["--strict"])):
            rc, out, err = run(
                [BIN, "-fsyntax-only"] + extra + ["--sanitize=none", path]
            )
            combined = (out + err).strip()
            record(
                name + "_" + mode,
                rc == 0 and "[CPLUS-RACE] DETECTED" not in combined,
                f"rc={rc} output={combined[:200]}",
            )

    for name, src, want in WAVE3_UNSAFE:
        path = os.path.join(CASE_DIR, name + ".c")
        with open(path, "w") as f:
            f.write(src)
        rc, out, err = run(
            [BIN, "-fsyntax-only", "--strict", "--sanitize=none", path]
        )
        combined = (out + err).strip()
        record(
            name,
            rc != 0 and want in combined,
            f"rc={rc} want={want!r} found={want in combined} "
            f"diag={combined.splitlines()[:1]}",
        )

    # Issue #886: one pthread_create call is one thread entry, so the
    # "multiple threads mutate shared global" rule must not fire for it.
    path = os.path.join(CASE_DIR, "single_thread_global_entry.c")
    with open(path, "w") as f:
        f.write(
            PRE
            + "static int g;\n"
            "static void *w(void *arg) { (void)arg; g++; return 0; }\n"
            "int main(void) { pthread_t t = 0; pthread_create(&t, 0, w, 0); "
            "pthread_join(t, 0); return 0; }\n"
        )
    rc, out, err = run([BIN, "-fsyntax-only", "--strict", "--sanitize=none", path])
    combined = (out + err).strip()
    multi = "multiple threads mutate shared global" in combined
    record(
        "single_thread_global_not_multithread",
        not multi,
        f"rc={rc} multi_thread_diag={multi}",
    )

    # Issue #938: a _Thread_local counter is per-thread, so it must be accepted
    # in every safety mode while the shared-global equivalent stays rejected.
    tls_path = os.path.join(CASE_DIR, "issue938_thread_local_counter_modes.c")
    with open(tls_path, "w") as f:
        f.write(wrap(
            "static _Thread_local int counter = 0;\n"
            "static void *w(void *arg) { (void)arg; "
            "for (int i = 0; i < 100; i++) counter++; return 0; }\n"
        ))
    for mode, extra in (("safe", []), ("default", ["--default"]),
                        ("strict", ["--strict"])):
        rc, out, err = run(
            [BIN, "-fsyntax-only"] + extra + ["--sanitize=none", tls_path]
        )
        combined = (out + err).strip()
        record(
            "issue938_thread_local_counter_" + mode,
            rc == 0 and "[CPLUS-RACE] DETECTED" not in combined,
            f"rc={rc} output={combined[:200]}",
        )
    shared_path = os.path.join(CASE_DIR, "issue938_shared_counter_race_modes.c")
    with open(shared_path, "w") as f:
        f.write(wrap(
            "static int counter = 0;\n"
            "static void *w(void *arg) { (void)arg; "
            "for (int i = 0; i < 100; i++) counter++; return 0; }\n"
        ))
    for mode, extra in (("safe", []), ("default", ["--default"]),
                        ("strict", ["--strict"])):
        rc, out, err = run(
            [BIN, "-fsyntax-only"] + extra + ["--sanitize=none", shared_path]
        )
        combined = (out + err).strip()
        record(
            "issue938_shared_counter_race_" + mode,
            rc != 0
            and "DETECTED unsynchronized write to shared location 'counter'"
            in combined,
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
