/* #279: arena generations come from an atomic, non-reusing counter, so a
 * reset invalidates the previous handle and consecutive generations differ. */
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/arena.hp"

int main(void) {
    error e = error();
    stdlib_set_error_callback((stdlib_error_callback)0);

    stdlib_arena a;
    if (stdlib_arena_init(&a, 4096u, &e) != STDLIB_OK) {
        print("FAIL arena init");
        return 1;
    }
    {
        stdlib_arena_handle h = stdlib_arena_mark(&a);
        if (!stdlib_arena_handle_valid(&h)) {
            print("FAIL handle valid");
            return 1;
        }
        stdlib_arena_do_reset(&a, &e);
        if (stdlib_arena_handle_valid(&h)) {
            print("FAIL stale handle accepted after reset");
            return 1;
        }
    }
    {
        uint64_t g1 = stdlib_arena_next_generation();
        uint64_t g2 = stdlib_arena_next_generation();
        if (g1 == 0u || g1 == g2) {
            print("FAIL arena generation reuse");
            return 1;
        }
    }
    stdlib_arena_destroy(&a, &e);
    print("ARENA_GENERATION_ATOMIC_OK");
    return 0;
}
