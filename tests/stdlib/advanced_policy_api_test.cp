/* Coverage test for the DataStack policy headers (stl_policies.hp,
 * stl_adaptors.hp).  The adaptor containers call the one-time C ABI shim in
 * examples/cplus_stl/adaptor_shim.cp; run_stdlib_tests.sh compiles and links
 * that shim for this test.  Real invocations only. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/datastack.hp"
#include "stdlib/arena.hp"
#include "stdlib/stl_policies.hp"
#include "stdlib/stl_adaptors.hp"

static int checks = 0;
static int failures = 0;
static void ck(int cond, const char *tag) {
    checks++;
    if (!cond) { failures++; printf("FAIL %s\n", tag); }
}

int main(void) {
    error e = error();
    stdlib_set_error_callback((stdlib_error_callback)0);

    /* stl_policies.hp */
    {
        stdlib_datastack *ds = cplus_stl_ds(data_stack, &e);
        cplus_stl_state *state = cplus_stl_get_state(data_stack, &e);
        void *block;
        cplus_stl_mark mark;
        cplus_stl_owner owner;
        cplus_stl_scope scope = cplus_stl_scope(data_stack, &e);
        ck(ds != (stdlib_datastack *)0, "policy_ds");
        ck(state != (cplus_stl_state *)0, "policy_state");
        ck(cplus_stl_can_alloc(data_stack, 32u, 16u) >= 0, "policy_can_alloc");
        block = cplus_stl_alloc(data_stack, 32u, 16u, &e);
        ck(block != (void *)0, "policy_alloc");
        ck(cplus_stl_pool_take(32u, 16u, &e) != (void *)0, "policy_pool_take");
        ck(cplus_stl_pool_put(block) == 1, "policy_pool_put");
        cplus_stl_pool_invalidate_from((unsigned char *)block);
        ck(cplus_stl_release(data_stack, block, 32u, &e) == STDLIB_OK,
           "policy_release");
        mark = cplus_stl_enter(data_stack, &e);
        ck(mark.policy == data_stack, "policy_enter");
        ck(cplus_stl_leave(data_stack, mark, &e) == 1, "policy_leave");
        mark = cplus_stl_enter(data_stack, &e);
        ck(cplus_stl_owner_init(&owner, data_stack, mark, &e) == STDLIB_OK,
           "policy_owner_init");
        ck(cplus_stl_owner_extend(&owner) == STDLIB_OK, "policy_owner_extend");
        ck(cplus_stl_owner_release(&owner, &e) == STDLIB_OK, "policy_owner_release");
        scope.drop();
    }

    /* stl_adaptors.hp */
    {
        int out = 0;
        stl_stack stack = stl_stack(cplus_stl_policy_arena, 8u);
        stl_queue queue = stl_queue(cplus_stl_policy_arena, 8u);
        stl_priority_queue pqueue = stl_priority_queue(cplus_stl_policy_arena, 8u);
        stl_hive hive = stl_hive(cplus_stl_policy_arena, 8u);
        ck(stack.push(1) == 0 && stack.push(5) == 0 && stack.push(3) == 0,
           "adaptor_stack_push");
        ck(stl_adaptor_scan_max(stack.handle, &out) == 0 && out == 5,
           "adaptor_scan_max");
        ck(stack.back(&out) == 0, "adaptor_stack_back");
        stack.drop();
        ck(queue.enqueue(1) == 0, "adaptor_queue_enqueue");
        queue.drop();
        ck(pqueue.push(4) == 0, "adaptor_pqueue_push");
        ck(pqueue.back(&out) == 0, "adaptor_pqueue_back");
        pqueue.drop();
        ck(hive.push(6) == 0, "adaptor_hive_push");
        ck(hive.back(&out) == 0, "adaptor_hive_back");
        hive.drop();
    }

    printf("ADVANCED_POLICY_API %d %d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
