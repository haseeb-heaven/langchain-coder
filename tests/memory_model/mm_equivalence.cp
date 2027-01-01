/* Deterministic memory-model equivalent-coverage test.
 *
 * The two legacy benchmarks removed in 8e8866ed (benchmarks/scoped_bump and
 * benchmarks/six_way/portable.goose) verified the scoped/bump memory model
 * against the dynamic-heap model using wall-clock buckets.  Wall-clock gates
 * are flaky and are not evidence, so this replaces them with the *deterministic
 * properties* those benchmarks were standing in for:
 *
 *   1. bump: N scoped allocations on the thread data stack all succeed, are
 *      non-NULL, distinct, zero-initialised and 16-byte aligned;
 *   2. one-store scope release: leaving the scratch scope restores the data
 *      stack top to its entry value in one step and the space is reusable;
 *   3. heap parity: the same N allocations succeed through stdlib_alloc and
 *      are individually released;
 *   4. exhaust/refuse: an over-large request is refused with an error rather
 *      than overflowing the stack.
 *
 * Output is a fixed summary line compared by tests/memory_model/run.sh.
 */
#include <stdio.h>
#include <string.h>

#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/alloc_iface.hp"
#include "stdlib/datastack.hp"

static int mm_checks = 0;
static int mm_fails = 0;

static void mm_check(const char *name, int cond) {
    ++mm_checks;
    if (!cond) {
        ++mm_fails;
        printf("MM_PROP_FAIL %s\n", name);
    }
}

int main(void) {
    error e = error();
    stdlib_set_error_callback((stdlib_error_callback)0);

    enum { N = 4096, SLOT = 32 };

    stdlib_datastack *ds = stdlib_thread_datastack(&e);
    mm_check("datastack", ds != (stdlib_datastack *)0);
    if (ds == (stdlib_datastack *)0) {
        printf("MM_PROP %d %d %d\n", mm_checks, 0, mm_fails);
        return 1;
    }

    unsigned char *top_before = ds->top;
    unsigned char *bump_ptrs[N];
    int all_ok = 1;
    int distinct = 1;
    int aligned = 1;
    int zeroed = 1;
    {
        stdlib_scratch_mark mark = stdlib_scratch_enter(ds);
        for (int i = 0; i < N; ++i) {
            unsigned char *p = (unsigned char *)stdlib_datastack_alloc(
                ds, SLOT, 16, &e);
            bump_ptrs[i] = p;
            if (p == (unsigned char *)0) {
                all_ok = 0;
                break;
            }
            if (((uintptr_t)p & 15u) != 0)
                aligned = 0;
            for (size_t b = 0; b < SLOT; ++b)
                if (p[b] != 0)
                    zeroed = 0;
            for (int j = 0; j < i; ++j)
                if (bump_ptrs[j] == p)
                    distinct = 0;
        }
        mm_check("bump_alloc_ok", all_ok);
        mm_check("bump_distinct", distinct);
        mm_check("bump_aligned", aligned);
        mm_check("bump_zeroed", zeroed);
        mm_check("bump_advanced", ds->top > top_before);

        /* one-store scope release */
        stdlib_scratch_leave(ds, mark);
    }
    mm_check("scope_release_one_store", ds->top == top_before);

    /* space is reusable after release */
    {
        stdlib_scratch_mark mark = stdlib_scratch_enter(ds);
        void *again = stdlib_datastack_alloc(ds, SLOT, 16, &e);
        mm_check("reuse_after_release", again != (void *)0);
        stdlib_datastack_alloc(ds, SLOT, 16, &e);
        stdlib_scratch_leave(ds, mark);
    }
    mm_check("reuse_then_release", ds->top == top_before);

    /* heap parity for the same count/size */
    int heap_ok = 1;
    void *heap_ptrs[N];
    for (int i = 0; i < N; ++i)
        heap_ptrs[i] = (void *)0; /* initialise so cleanup never reads garbage */
    for (int i = 0; i < N; ++i) {
        void *p = stdlib_alloc(SLOT);
        heap_ptrs[i] = p;
        if (p == (void *)0) {
            heap_ok = 0;
            break;
        }
        ((unsigned char *)p)[0] = (unsigned char)(unsigned int)(i & 0xFF);
    }
    mm_check("heap_alloc_ok", heap_ok);
    for (int i = 0; i < N; ++i)
        if (heap_ptrs[i] != (void *)0)
            stdlib_release(heap_ptrs[i]);

    /* over-large request is refused with an error, not an overflow */
    {
        stdlib_scratch_mark mark = stdlib_scratch_enter(ds);
        error big = error();
        void *p = stdlib_datastack_alloc(ds, (size_t)-1 - 4096u, 16, &big);
        mm_check("oversize_refused", p == (void *)0 && big.status != STDLIB_OK);
        stdlib_scratch_leave(ds, mark);
    }
    mm_check("final_top_restored", ds->top == top_before);

    printf("MM_PROP %d %d %d\n", mm_checks, mm_checks - mm_fails, mm_fails);
    return mm_fails == 0 ? 0 : 1;
}
