/* Regressions for default-allocator alignment and realloc validation. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/alloc_iface.hp"
#include "stdlib/datastack.hp"
#include "stdlib/mempool.hp"

static int is_aligned(const void *p, size_t align) {
    return ((uintptr_t)p & (uintptr_t)(align - 1u)) == 0u;
}

static int test_default_alloc_align(void) {
    error e = error();
    void *p = stdlib_allocate((stdlib_allocator *)0, 32u, 32u, &e);
    if (p != (void *)0) {
        stdlib_release(p);
        printf("FAIL default alloc align should refuse\n");
        return 1;
    }
    if (e.code() != CPLUS_EXIT_UNSUPPORTED) {
        printf("FAIL default alloc align code\n");
        return 1;
    }
    return 0;
}

static int test_default_realloc_align(void) {
    error e = error();
    unsigned char *p = (unsigned char *)stdlib_alloc(32u);
    void *q;
    if (p == (unsigned char *)0) { printf("FAIL default realloc alloc\n"); return 1; }
    memset(p, 0xAB, 32u);
    q = stdlib_reallocate((stdlib_allocator *)0, p, 32u, 64u, 32u, &e);
    if (q != (void *)0) {
        stdlib_release(q);
        printf("FAIL default realloc align should refuse\n");
        return 1;
    }
    if (e.code() != CPLUS_EXIT_UNSUPPORTED) {
        printf("FAIL default realloc align code\n");
        return 1;
    }
    if (p[0] != 0xABu) { printf("FAIL default realloc corrupted\n"); return 1; }
    stdlib_release(p);
    return 0;
}

static int test_pool_realloc_invalid_old(void) {
    error e = error();
    stdlib_mem_pool pool;
    stdlib_allocator a;
    unsigned char bogus[64];
    void *q;
    memset(bogus, 0, sizeof(bogus));
    if (stdlib_mem_pool_init(&pool, 64u, 4u, &e) != STDLIB_OK) {
        printf("FAIL pool init\n"); return 1;
    }
    a = stdlib_mem_pool_as_allocator(&pool);
    q = stdlib_reallocate(&a, bogus + 16, 16u, 32u, 16u, &e);
    if (q != (void *)0) {
        printf("FAIL pool realloc invalid old should refuse\n");
        stdlib_deallocate(&a, q, 32u);
        stdlib_mem_pool_destroy(&pool, &e);
        return 1;
    }
    if (pool.live != 0u) {
        printf("FAIL pool realloc leaked slot\n");
        stdlib_mem_pool_destroy(&pool, &e);
        return 1;
    }
    stdlib_mem_pool_destroy(&pool, &e);
    return 0;
}

static int test_datastack_realloc_alignment(void) {
    error e = error();
    stdlib_datastack ds;
    unsigned char *p;
    unsigned char *q;
    if (stdlib_datastack_init(&ds, 4096u, &e) != STDLIB_OK) {
        printf("FAIL ds init\n"); return 1;
    }
    p = (unsigned char *)stdlib_datastack_alloc(&ds, 16u, 16u, &e);
    if (p == (unsigned char *)0) { printf("FAIL ds alloc\n"); return 1; }
    memset(p, 0xCD, 16u);
    q = (unsigned char *)stdlib_datastack_realloc(&ds, p, 16u, 32u, 32u, &e);
    if (q == (unsigned char *)0) {
        printf("FAIL ds realloc align refused\n");
        stdlib_datastack_destroy(&ds, &e);
        return 1;
    }
    if (!is_aligned(q, 32u)) {
        printf("FAIL ds realloc not aligned\n");
        stdlib_datastack_destroy(&ds, &e);
        return 1;
    }
    if (q[0] != 0xCDu) {
        printf("FAIL ds realloc corrupted\n");
        stdlib_datastack_destroy(&ds, &e);
        return 1;
    }
    stdlib_datastack_destroy(&ds, &e);
    return 0;
}

int main(void) {
    if (test_default_alloc_align()) return 1;
    if (test_default_realloc_align()) return 1;
    if (test_pool_realloc_invalid_old()) return 1;
    if (test_datastack_realloc_alignment()) return 1;
    printf("ALLOCATOR_ALIGNMENT_REGRESSION_OK\n");
    return 0;
}
