/* ABI layout regression guard for the stdlib public structs/classes.
 *
 * Captured on develop@9c15a758 (macOS arm64, LP64). The stdlib hardening
 * changes touched function bodies only; this test fails if any sizeof or
 * alignof below drifts from the recorded baseline on an LP64 target.
 */
#include <stdio.h>
#include <stddef.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/alloc_iface.hp"
#include "stdlib/arena.hp"
#include "stdlib/datastack.hp"
#include "stdlib/mempool.hp"
#include "stdlib/collections.hp"
#include "stdlib/string.hp"
#include "stdlib/vector.hp"
#include "stdlib/view_lifetime.hp"

static int hab_checks = 0;
static int hab_failures = 0;

static void hab_ck(const char *tag, int cond) {
    hab_checks++;
    if (!cond)
        hab_failures++;
    printf("%s %d\n", tag, cond ? 1 : 0);
}

#define HAB_SIZE(ty, bytes, align)                                            \
    hab_ck("abi_" #ty, sizeof(ty) == (size_t)(bytes) &&                       \
                             _Alignof(ty) == (size_t)(align))

int main(void) {
    if (sizeof(void *) != 8u || sizeof(int) != 4u) {
        printf("abi_skip_non_lp64 1\n");
        printf("HARDENING_ABI_LAYOUT 1 0\n");
        return 0;
    }
    HAB_SIZE(stdlib_allocator, 40, 8);
    HAB_SIZE(stdlib_arena, 80, 8);
    HAB_SIZE(stdlib_arena_block, 32, 8);
    HAB_SIZE(stdlib_datastack, 56, 8);
    HAB_SIZE(stdlib_mem_pool, 64, 8);
    HAB_SIZE(stdlib_view_slot, 40, 8);
    HAB_SIZE(string, 40, 8);
    HAB_SIZE(string_view, 32, 8);
    HAB_SIZE(vector, 48, 8);
    HAB_SIZE(slice, 48, 8);
    HAB_SIZE(intmap, 48, 8);
    HAB_SIZE(strmap, 48, 8);
    HAB_SIZE(intset, 40, 8);
    HAB_SIZE(deque, 32, 8);
    HAB_SIZE(list, 24, 8);
    HAB_SIZE(stack, 24, 8);
    HAB_SIZE(queue, 32, 8);
    printf("HARDENING_ABI_LAYOUT %d %d\n", hab_checks, hab_failures);
    return hab_failures == 0 ? 0 : 1;
}
