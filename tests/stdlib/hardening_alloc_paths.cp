/* Regression coverage for allocator reallocation failure and ownership paths.
 *
 * Positive + negative checks for:
 *   - checked-heap reallocate with old_size == 0 releases the old block
 *     (previously leaked; telemetry balance proves it)
 *   - checked-heap reallocate failure reports STDLIB_CATEGORY_MEMORY /
 *     CPLUS_EXIT_RESOURCE on the error and leaves the old block live
 *   - arena reallocate(NULL, 0, n) behaves like an allocation
 *   - arena reallocate(NULL, non-zero-old, n) is refused as implausible
 *   - arena reallocate of a live block copies the old payload
 */
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/alloc_iface.hp"
#include "stdlib/arena.hp"

static int ha_checks = 0;
static int ha_failures = 0;

static void ha_ck(const char *tag, int cond) {
    ha_checks++;
    if (!cond)
        ha_failures++;
    printf("%s %d\n", tag, cond ? 1 : 0);
}

static long long ha_live(void) {
    stdlib_telemetry_stats tm;
    stdlib_telemetry_snapshot(&tm);
    return (long long)tm.alloc_count - (long long)tm.free_count;
}

static void ha_heap_zero_old(void) {
    error err = error();
    stdlib_allocator heap = stdlib_heap_allocator();
    void *p;
    void *q;

    p = stdlib_allocate(&heap, 16u, 16u, &err);
    ha_ck("heap_alloc_p", p != (void *)0 && !err.failed_now());
    q = stdlib_reallocate(&heap, p, 0u, 32u, 16u, &err);
    ha_ck("heap_realloc_zero_old_ok", q != (void *)0 && !err.failed_now());
    ha_ck("heap_realloc_zero_old_released", ha_live() == 1);
    stdlib_deallocate(&heap, q, 32u);
    ha_ck("heap_realloc_zero_old_balanced", ha_live() == 0);
}

static void ha_heap_copy(void) {
    error err = error();
    stdlib_allocator heap = stdlib_heap_allocator();
    void *p;
    void *q;
    unsigned char *bytes;

    p = stdlib_allocate(&heap, 16u, 16u, &err);
    bytes = (unsigned char *)p;
    ha_ck("heap_copy_alloc", p != (void *)0);
    memset(bytes, 0x5A, 16u);
    q = stdlib_reallocate(&heap, p, 16u, 32u, 16u, &err);
    ha_ck("heap_copy_ok", q != (void *)0 && !err.failed_now());
    ha_ck("heap_copy_bytes",
          q != (void *)0 &&
              memcmp(q, "\x5A\x5A\x5A\x5A\x5A\x5A\x5A\x5A", 8u) == 0);
    ha_ck("heap_copy_old_released", ha_live() == 1);
    stdlib_deallocate(&heap, q, 32u);
    ha_ck("heap_copy_balanced", ha_live() == 0);
}

static void ha_heap_fail(void) {
    error err = error();
    stdlib_allocator heap = stdlib_heap_allocator();
    stdlib_telemetry_stats before_alloc;
    stdlib_telemetry_stats after;
    void *h;
    void *r;

    stdlib_telemetry_reset();
    h = stdlib_allocate(&heap, 16u, 16u, &err);
    ha_ck("heap_fail_alloc", h != (void *)0);
    stdlib_telemetry_snapshot(&before_alloc);
    stdlib_alloc_fail_at(1);
    r = stdlib_reallocate(&heap, h, 16u, 32u, 16u, &err);
    stdlib_alloc_fail_reset();
    stdlib_telemetry_snapshot(&after);
    ha_ck("heap_fail_null", r == (void *)0);
    ha_ck("heap_fail_err_set", err.failed_now() != 0);
    ha_ck("heap_fail_err_category", err.category() == STDLIB_CATEGORY_MEMORY);
    ha_ck("heap_fail_err_code", (int)err.code() == (int)CPLUS_EXIT_RESOURCE);
    /* No release was recorded: the old block is still owned by the caller. */
    ha_ck("heap_fail_nothing_released",
          after.free_count == before_alloc.free_count &&
              after.alloc_count == before_alloc.alloc_count);
    ha_ck("heap_fail_recorded",
          after.alloc_failures > before_alloc.alloc_failures);
}

static void ha_arena_null(void) {
    error err = error();
    stdlib_arena a;
    void *p;
    unsigned char *b;
    size_t used_before;
    size_t before_bad;
    void *bad;
    int rc;

    rc = stdlib_arena_init(&a, 512u, &err);
    ha_ck("arena_init", rc == STDLIB_OK);
    used_before = stdlib_arena_used(&a);
    p = stdlib_arena_realloc(&a, (void *)0, 0u, 16u, 16u, &err);
    ha_ck("arena_realloc_null_ok", p != (void *)0 && !err.failed_now());
    ha_ck("arena_realloc_null_used", stdlib_arena_used(&a) > used_before);
    b = (unsigned char *)p;
    if (p != (void *)0) {
        memset(b, 7, 16u);
        ha_ck("arena_realloc_null_writable", b[0] == 7 && b[15] == 7);
    }
    before_bad = stdlib_arena_used(&a);
    bad = stdlib_arena_realloc(&a, (void *)0, 8u, 16u, 16u, &err);
    ha_ck("arena_realloc_null_old_refused", bad == (void *)0);
    ha_ck("arena_realloc_null_old_err", err.failed_now() != 0);
    ha_ck("arena_realloc_null_old_category",
          err.category() == STDLIB_CATEGORY_INVALID);
    ha_ck("arena_realloc_null_old_untouched",
          stdlib_arena_used(&a) == before_bad);
    stdlib_arena_destroy(&a, &err);
}

static void ha_arena_copy(void) {
    error err = error();
    stdlib_arena a;
    void *x;
    void *y;
    unsigned char expected[16];
    int i;

    stdlib_arena_init(&a, 512u, &err);
    x = stdlib_arena_alloc(&a, 16u, 16u, &err);
    ha_ck("arena_copy_alloc", x != (void *)0);
    if (x != (void *)0) {
        unsigned char *xb = (unsigned char *)x;
        for (i = 0; i < 16; i++) {
            xb[i] = (unsigned char)(i + 1);
            expected[i] = (unsigned char)(i + 1);
        }
    }
    /* Allocate something so the reallocated block is not the top of stack. */
    (void)stdlib_arena_alloc(&a, 16u, 16u, &err);
    y = stdlib_arena_realloc(&a, x, 16u, 32u, 16u, &err);
    ha_ck("arena_copy_ok", y != (void *)0 && !err.failed_now());
    ha_ck("arena_copy_bytes",
          y != (void *)0 && memcmp(y, expected, 16u) == 0);
    stdlib_arena_destroy(&a, &err);
}

int main(void) {
    stdlib_telemetry_set_enabled(1);
    stdlib_telemetry_reset();
    stdlib_alloc_fail_reset();

    ha_heap_zero_old();
    ha_heap_copy();
    ha_heap_fail();
    ha_arena_null();
    ha_arena_copy();

    printf("HARDENING_ALLOC_PATHS %d %d\n", ha_checks, ha_failures);
    return ha_failures == 0 ? 0 : 1;
}
