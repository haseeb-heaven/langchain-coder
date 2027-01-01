/* #282: a stale pool handle must not free a reused slot. */
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/mempool.hp"

int main(void) {
    error e = error();
    stdlib_mem_pool p;
    stdlib_pool_handle old_h;
    stdlib_pool_handle new_h;
    unsigned char *old_bytes;
    unsigned char *new_bytes;

    if (stdlib_mem_pool_init(&p, 32u, 1u, &e) != STDLIB_OK) {
        print("FAIL init");
        return 1;
    }
    if (stdlib_mem_pool_alloc_handle(&p, &old_h, &e) != STDLIB_OK || old_h.ptr == (void *)0) {
        print("FAIL alloc old");
        return 1;
    }
    old_bytes = (unsigned char *)old_h.ptr;
    old_bytes[0] = 0xAA;

    stdlib_mem_pool_release_checked(&p, old_h.ptr, old_h.generation, &e);
    if (e.failed_now()) {
        print("FAIL release old");
        return 1;
    }
    if (stdlib_mem_pool_alloc_handle(&p, &new_h, &e) != STDLIB_OK || new_h.ptr == (void *)0) {
        print("FAIL alloc new");
        return 1;
    }
    if (new_h.ptr != old_h.ptr) {
        print("FAIL slot not reused");
        return 1;
    }
    new_bytes = (unsigned char *)new_h.ptr;
    new_bytes[0] = 0xCC;

    /* Stale handle must be refused and must not free the new occupant. */
    error_reset(&e);
    stdlib_mem_pool_release_checked(&p, old_h.ptr, old_h.generation, &e);
    if (e.code() != CPLUS_EXIT_DOUBLE_FREE) {
        print("FAIL stale release code");
        return 1;
    }
    if (p.live != 1u) {
        print("FAIL live count changed");
        return 1;
    }
    if (new_bytes[0] != 0xCC) {
        print("FAIL new occupant corrupted");
        return 1;
    }

    error_reset(&e);
    stdlib_mem_pool_release_checked(&p, new_h.ptr, new_h.generation, &e);
    if (e.failed_now() || p.live != 0u) {
        print("FAIL release new");
        return 1;
    }
    stdlib_mem_pool_destroy(&p, &e);
    print("MEMPOOL_STALE_HANDLE_OK");
    return 0;
}
