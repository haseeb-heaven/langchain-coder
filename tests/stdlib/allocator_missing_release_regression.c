/* Regressions for custom allocators without release callbacks and DataStack
 * null-pointer realloc contract. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/alloc_iface.hp"
#include "stdlib/datastack.hp"
#include "stdlib/mempool.hp"

typedef struct norelease_ctx {
    stdlib_mem_pool pool;
    int alloc_calls;
} norelease_ctx;

static void *norelease_alloc(void *ctx, size_t size, size_t align) {
    norelease_ctx *c = (norelease_ctx *)ctx;
    error e = error();
    (void)align;
    c->alloc_calls++;
    return stdlib_mem_pool_alloc(&c->pool, &e);
}

static int test_custom_realloc_missing_release(void) {
    error e = error();
    norelease_ctx ctx;
    stdlib_allocator a;
    void *p;
    void *q;
    memset(&ctx, 0, sizeof(ctx));
    if (stdlib_mem_pool_init(&ctx.pool, 64u, 4u, &e) != STDLIB_OK) {
        printf("FAIL init\n"); return 1;
    }
    a.ctx = &ctx;
    a.alloc = norelease_alloc;
    a.realloc = (void *)0;
    a.release = (void *)0;
    a.reset = (void *)0;

    p = stdlib_allocate(&a, 16u, 16u, &e);
    if (p == (void *)0) { printf("FAIL alloc\n"); return 1; }
    ((unsigned char *)p)[0] = 0x41;

    q = stdlib_reallocate(&a, p, 16u, 32u, 16u, &e);
    if (q != (void *)0) { printf("FAIL missing release should refuse\n"); return 1; }
    if (e.code() != CPLUS_EXIT_UNSUPPORTED) { printf("FAIL wrong code\n"); return 1; }
    if (((unsigned char *)p)[0] != 0x41) { printf("FAIL original corrupted\n"); return 1; }

    /* NULL old pointer is an allocation request, not a realloc of live memory. */
    q = stdlib_reallocate(&a, (void *)0, 0u, 32u, 16u, &e);
    if (q == (void *)0) { printf("FAIL null realloc alloc\n"); return 1; }

    /* deallocate must not cross allocator ownership; it should report, not free via heap. */
    stdlib_deallocate(&a, q, 32u);
    stdlib_deallocate(&a, p, 16u);
    stdlib_mem_pool_destroy(&ctx.pool, &e);
    return 0;
}

static int test_datastack_realloc_null(void) {
    error e = error();
    stdlib_datastack ds;
    unsigned char *p;
    if (stdlib_datastack_init(&ds, 4096u, &e) != STDLIB_OK) {
        printf("FAIL ds init\n"); return 1;
    }
    p = (unsigned char *)stdlib_datastack_realloc(&ds, (void *)0, 0u, 32u, 0u, &e);
    if (p == (unsigned char *)0) { printf("FAIL ds null realloc align0\n"); return 1; }
    if (((uintptr_t)p & (uintptr_t)(STDLIB_ALIGN_DEFAULT - 1u)) != 0u) {
        printf("FAIL ds null realloc align0 misaligned\n"); return 1;
    }
    p[0] = 0x7C;
    if (p[0] != 0x7Cu) { printf("FAIL ds write\n"); return 1; }

    error_reset(&e);
    p = (unsigned char *)stdlib_datastack_realloc(&ds, (void *)0, 0u, 32u, 16u, &e);
    if (p == (unsigned char *)0) { printf("FAIL ds null realloc align16\n"); return 1; }
    if (((uintptr_t)p & 15u) != 0u) { printf("FAIL ds null realloc align16 misaligned\n"); return 1; }

    error_reset(&e);
    p = (unsigned char *)stdlib_datastack_realloc(&ds, (void *)0, 8u, 16u, 16u, &e);
    if (p != (unsigned char *)0) { printf("FAIL ds null+oldsize should fail\n"); return 1; }
    if (e.code() != CPLUS_EXIT_BOUNDS) { printf("FAIL ds null+oldsize code\n"); return 1; }
    stdlib_datastack_destroy(&ds, &e);
    return 0;
}

int main(void) {
    if (test_custom_realloc_missing_release()) return 1;
    if (test_datastack_realloc_null()) return 1;
    printf("ALLOCATOR_MISSING_RELEASE_OK\n");
    return 0;
}
