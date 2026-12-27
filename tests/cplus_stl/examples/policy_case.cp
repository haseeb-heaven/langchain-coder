/* C+ policy case, parameterised by -DPOLICY_TAG=<arena|stack|data_stack|scope>.
 *
 * Allocates under one policy tag, grows into a second chained segment, checks
 * that the earlier element pointers still hold their values, then rewinds the
 * scope and checks that storage is reused.  Telemetry must observe zero
 * allocator calls; the gate also greps every source for allocator tokens.
 */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/stl_policies.hp"

#ifndef POLICY_TAG
#define POLICY_TAG cplus_stl_policy_arena
#endif
#define STR_IMPL(x) #x
#define STR(x) STR_IMPL(x)
#define SLOT_FN(P, T) SLOT_FN_IMPL(P, T)
#define SLOT_FN_IMPL(P, T) cplus_stl_slots_##P##_##T

/* POLICY_TAG is the second (template-like) argument of the generic slot
 * factory; the generated helper dispatches through cplus_stl_alloc. */
CPLUS_STL_SLOTS(int, POLICY_TAG)

int main(void) {
    error status = error();
    stdlib_telemetry_stats stats;
    int * CPLUS_NULLABLE first = (int *)0;
    int * CPLUS_NULLABLE later = (int *)0;
    int * CPLUS_NULLABLE again = (int *)0;
    int alloc_ok = 0, grown = 0, stable = 0, reused = 0;
    unsigned long long alloc_calls = 0, release_calls = 0;

    stdlib_telemetry_set_enabled(1);
    stdlib_telemetry_reset();
    {
        cplus_stl_scope frame = cplus_stl_scope(POLICY_TAG, &status);
        first = SLOT_FN(POLICY_TAG, int)(256u, &status);
        if (first != (int *)0) { first[0] = 111; first[255] = 222; }
        later = SLOT_FN(POLICY_TAG, int)(2048u, &status);
        if (later != (int *)0) { later[0] = 333; later[2047] = 444; }
        alloc_ok = (first != (int *)0);
        grown = (alloc_ok && later != (int *)0 && later != first);
        stable = (grown && first[0] == 111 && first[255] == 222 &&
                  later[0] == 333 && later[2047] == 444);
        {
            cplus_stl_scope inner = cplus_stl_scope(POLICY_TAG, &status);
            later = SLOT_FN(POLICY_TAG, int)(8192u, &status);
            if (later != (int *)0) { later[0] = 333; later[8191] = 444; }
            inner.drop();
            stable = (stable && later != first && first[0] == 111 &&
                      first[255] == 222);
        }
        frame.drop();
    }
    again = SLOT_FN(POLICY_TAG, int)(256u, &status);
    reused = (again == first);
    stdlib_telemetry_snapshot(&stats);
    alloc_calls = stats.alloc_count;
    release_calls = stats.free_count;
    printf("POLICY %s alloc=%d grown=%d stable=%d reused=%d alloc_calls=%llu release_calls=%llu\n",
           STR(POLICY_TAG), alloc_ok, grown, stable, reused, alloc_calls, release_calls);
    return 0;
}
