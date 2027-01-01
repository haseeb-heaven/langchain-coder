/* Regressions for allocator realloc fallback ownership and pool pre-validation. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/alloc_iface.hp"
#include "stdlib/mempool.hp"

typedef struct custom_alloc_ctx {
    stdlib_mem_pool pool;
    int release_calls;
} custom_alloc_ctx;

static void *custom_alloc(void *ctx, size_t size, size_t align) {
    custom_alloc_ctx *c = (custom_alloc_ctx *)ctx;
    error e = error();
    (void)align;
    return stdlib_mem_pool_alloc(&c->pool, &e);
}

static void custom_release(void *ctx, void *ptr, size_t size) {
    custom_alloc_ctx *c = (custom_alloc_ctx *)ctx;
    error e = error();
    (void)size;
    c->release_calls++;
    stdlib_mem_pool_release(&c->pool, ptr, &e);
}

static int test_custom_realloc_fallback(void) {
    error e = error();
    custom_alloc_ctx ctx;
    stdlib_allocator a;
    void *p;
    void *q;
    memset(&ctx, 0, sizeof(ctx));
    if (stdlib_mem_pool_init(&ctx.pool, 64u, 4u, &e) != STDLIB_OK) {
        printf("FAIL custom init\n"); return 1;
    }
    a.ctx = &ctx;
    a.alloc = custom_alloc;
    a.realloc = (void *)0;
    a.release = custom_release;
    a.reset = (void *)0;
    p = stdlib_allocate(&a, 16u, 16u, &e);
    if (p == (void *)0) { printf("FAIL custom alloc\n"); return 1; }
    memset(p, 0x5A, 16u);
    q = stdlib_reallocate(&a, p, 16u, 32u, 16u, &e);
    if (q == (void *)0) { printf("FAIL custom realloc\n"); return 1; }
    if (ctx.release_calls != 1) { printf("FAIL custom release not used\n"); return 1; }
    if (memcmp(q, "\x5A\x5A\x5A\x5A", 4) != 0) { printf("FAIL custom copy\n"); return 1; }
    stdlib_deallocate(&a, q, 32u);
    if (ctx.release_calls != 2) { printf("FAIL custom deallocate\n"); return 1; }
    stdlib_mem_pool_destroy(&ctx.pool, &e);
    return 0;
}

static int test_pool_realloc_invalid_old_no_copy(void) {
    error e = error();
    stdlib_mem_pool pool;
    stdlib_allocator a;
    void *q;
    if (stdlib_mem_pool_init(&pool, 64u, 4u, &e) != STDLIB_OK) {
        printf("FAIL pool init\n"); return 1;
    }
    a = stdlib_mem_pool_as_allocator(&pool);
    q = stdlib_reallocate(&a, (void *)0x1, 16u, 32u, 16u, &e);
    if (q != (void *)0) {
        printf("FAIL invalid old should refuse\n");
        stdlib_deallocate(&a, q, 32u);
        stdlib_mem_pool_destroy(&pool, &e);
        return 1;
    }
    if (pool.live != 0u) {
        printf("FAIL invalid old leaked\n");
        stdlib_mem_pool_destroy(&pool, &e);
        return 1;
    }
    stdlib_mem_pool_destroy(&pool, &e);
    return 0;
}

int main(void) {
    if (test_custom_realloc_fallback()) return 1;
    if (test_pool_realloc_invalid_old_no_copy()) return 1;
    printf("ALLOCATOR_REALLOC_OWNERSHIP_OK\n");
    return 0;
}
