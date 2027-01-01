/* #281: MemoryPool allocator adapter must honor/reject requested alignment. */
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/mempool.hp"

static int is_aligned(const void *p, size_t align) {
    return ((uintptr_t)p & (uintptr_t)(align - 1u)) == 0u;
}

int main(void) {
    error e = error();
    stdlib_mem_pool p;
    stdlib_allocator a;
    void *v16;
    void *v32;
    void *v64;
    if (stdlib_mem_pool_init(&p, 128u, 8u, &e) != STDLIB_OK) {
        print("FAIL init");
        return 1;
    }
    a = stdlib_mem_pool_as_allocator(&p);

    v16 = stdlib_allocate(&a, 32u, 16u, &e);
    if (v16 == (void *)0 || !is_aligned(v16, 16u)) {
        print("FAIL align16");
        return 1;
    }
    stdlib_deallocate(&a, v16, 32u);

    v32 = stdlib_allocate(&a, 32u, 32u, &e);
    if (v32 != (void *)0) {
        print("FAIL align32 should be refused");
        return 1;
    }
    if (e.code() != CPLUS_EXIT_UNSUPPORTED) {
        print("FAIL align32 error code");
        return 1;
    }

    error_reset(&e);
    v64 = stdlib_allocate(&a, 32u, 64u, &e);
    if (v64 != (void *)0) {
        print("FAIL align64 should be refused");
        return 1;
    }
    if (e.code() != CPLUS_EXIT_UNSUPPORTED) {
        print("FAIL align64 error code");
        return 1;
    }

    stdlib_mem_pool_destroy(&p, &e);
    print("MEMPOOL_ALIGNMENT_OK");
    return 0;
}
