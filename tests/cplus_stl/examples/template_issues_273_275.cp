/* Regression tests for issues #273, #274, and #275:
 *  - #273: stack-policy assoc_core containers reclaim all 6 backing arrays
 *          in reverse order, including odd-sized K/V types.
 *  - #274: failed map construction leaves zero-initialized released state.
 *  - #275: failed map set() rolls back owner.marks extension.
 */
#include "stdlib/ctl/ctl.hp"
#include "stdlib/stl/assoc_core.hp"
#include <stdio.h>

typedef struct OddVal { char raw[7]; } OddVal;

STL_ASSOC_DEF(odd_stack_map, unsigned char, OddVal, stack,
              STL_M_SORTED, 0)

int main(void) {
    /* #273: verify DataStack top returns to exact baseline after init/drop. */
    stdlib_datastack *ds = stl_assoc_stack();
    if (ds == (stdlib_datastack *)0) return 1;
    unsigned char *baseline_top = ds->top;

    for (int i = 0; i < 8; ++i) {
        odd_stack_map m;
        odd_stack_map_init(&m);
        if (m.keys == (unsigned char *)0) return 2;
        if (ds->top <= baseline_top) return 3;
        OddVal v = {{1, 2, 3, 4, 5, 6, (char)i}};
        if (odd_stack_map_insert(&m, (unsigned char)i, v) != 0) return 4;
        odd_stack_map_drop(&m);
        if (ds->top != baseline_top) return 5;
    }

    /* #274: failed map construction leaves deterministic empty/released state. */
    {
        error e = error();
        cplus_stl_mark held[CPLUS_STL_MAX_SCOPES];
        size_t held_n = 0u;
        while (held_n < CPLUS_STL_MAX_SCOPES) {
            cplus_stl_mark mk = cplus_stl_enter(cplus_stl_policy_arena, &e);
            if (mk.policy < 0) break;
            held[held_n++] = mk;
        }
        map<int, int, arena> failed_m;
        while (held_n > 0u) {
            --held_n;
            cplus_stl_leave(cplus_stl_policy_arena, held[held_n], &e);
        }
        if (failed_m.size() != 0u || !failed_m.empty() || !failed_m.is_empty())
            return 10;
        int out_v = -1;
        if (failed_m.find(1, &out_v) != 0 || out_v != -1) return 11;
        if (failed_m.contains(1) != 0) return 12;
        if (failed_m.set(1, 42) != 0) return 13;
        if (failed_m.remove(1) != 0) return 14;
        int kbuf[2] = {0};
        int vbuf[2] = {0};
        if (failed_m.keys(kbuf, 2u) != 0u || failed_m.values(vbuf, 2u) != 0u)
            return 15;
        failed_m.clear();
        failed_m.drop();
    }

    /* #275: failed set() rolls back owner.marks and allows subsequent set(). */
    {
        map<int, string<arena>, arena> sm;
        map<int, vector<int, stack>, arena> vm;
        if (!sm.set(1, "ok")) return 20;

        vector<int, stack> row;
        row.push(7);
        if (!vm.set(1, row)) return 21;

        cplus_stl_mark_node *sm_marks_before = sm.owner.marks;
        cplus_stl_mark_node *vm_marks_before = vm.owner.marks;

        for (int i = 0; i < 8; ++i) {
            cplus_ctl_inject_alloc_failure(1);
            if (sm.set(10 + i, "fail") != 0) return 22;
            cplus_ctl_inject_alloc_failure(0);
            if (sm.owner.marks != sm_marks_before) return 24;

            cplus_ctl_inject_alloc_failure(1);
            if (vm.set(10 + i, row) != 0) return 23;
            cplus_ctl_inject_alloc_failure(0);
            if (vm.owner.marks != vm_marks_before) return 25;
        }

        if (!sm.set(2, "after")) return 26;
        if (!vm.set(2, row)) return 27;
        sm.drop();
        vm.drop();
    }

    printf("ISSUES_273_275_OK\n");
    return 0;
}
