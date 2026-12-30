/* Internal positive tests for the 17 `internal` helpers in stdlib/memory.hp.
 * Living in the declaring directory (stdlib) this program is allowed to call
 * them; an ordinary application translation unit is rejected by the C+ front
 * end.  Every helper is exercised with successful and failing inputs and the
 * observable contract (return code, error category, buffer contents, handle
 * state) is asserted.  Prints "INTERNAL_MEMORY <checks> <failures>" and exits
 * non-zero on any failed assertion. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/memory.hp"

static int im_checks = 0;
static int im_failures = 0;

static void im_check(const char *tag, int cond) {
    im_checks++;
    if (!cond)
        im_failures++;
    printf("%s %d\n", tag, cond ? 1 : 0);
}

static int im_err_is(Error *e, int failed, int category, int code) {
    if (!failed)
        return e->failed_now() == 0 && e->category() == STDLIB_CATEGORY_OK &&
               e->code() == (int)CPLUS_EXIT_OK;
    return e->failed_now() == 1 && e->category() == category &&
           e->code() == code && e->what()[0] != '\0';
}

static int im_all_byte(const unsigned char *p, size_t n, unsigned char v) {
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] != v)
            return 0;
    return 1;
}

static void im_capacity_count_token(void) {
    void *p = stdlib_alloc(24);
    void *c = stdlib_calloc(6, 4);
    void *big = stdlib_alloc(100000);
    unsigned char stackbuf[8];
    size_t n = 999;

    im_check("cap_null", stdlib_mem_capacity((const void *)0) == 0);
    im_check("cap_stack", stdlib_mem_capacity((const void *)stackbuf) == 0);
    im_check("cap_alloc", p != (void *)0 && stdlib_mem_capacity(p) == 24);

    im_check("cnt_null", stdlib_mem_count((const void *)0, 1, &n) == -1 &&
                              n == 0);
    n = 999;
    im_check("cnt_null_out", stdlib_mem_count(p, 1, NULL) == -1);
    im_check("cnt_elem4", stdlib_mem_count(p, 4, &n) == 0 && n == 6);
    n = 0;
    im_check("cnt_default_elem",
             c != (void *)0 && stdlib_mem_count(c, 0, &n) == 0 && n == 6);
    n = 0;
    im_check("cnt_large_exact",
             big != (void *)0 && stdlib_mem_count(big, 1, &n) == 0 &&
                 n == 100000);
    im_check("cnt_stack", stdlib_mem_count((const void *)stackbuf, 1, &n) == -1 &&
                              n == 0);

    im_check("token_null", stdlib_mem_token((const void *)0) == 0);
    im_check("token_tracked", p != (void *)0 && stdlib_mem_token(p) != 0);

    stdlib_mem_release(&p);
    stdlib_mem_release(&c);
    stdlib_mem_release(&big);
}

static void im_check_and_key(void) {
    Error e = Error();
    void *p = stdlib_alloc(32);
    unsigned long long tok;
    unsigned char stackbuf[8];

    im_check("check_alloc", p != (void *)0);
    if (p == (void *)0)
        return;
    tok = stdlib_mem_token(p);
    im_check("check_ok", stdlib_mem_check(p, tok, &e) == STDLIB_OK &&
                             im_err_is(&e, 0, 0, 0));
    e.clear();
    im_check("check_token_zero_ok",
             stdlib_mem_check_token(p, 0ULL, &e) == STDLIB_OK &&
                 im_err_is(&e, 0, 0, 0));
    e.clear();
    im_check("check_token_stale",
             stdlib_mem_check_token(p, tok + 1ULL, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_LIFECYCLE,
                           CPLUS_EXIT_USE_AFTER_FREE));
    e.clear();
    im_check("check_null_invalid",
             stdlib_mem_check((const void *)0, 0ULL, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_INVALID,
                           CPLUS_EXIT_TYPE_CONFUSION));
    e.clear();
    im_check("check_stack_invalid",
             stdlib_mem_check((const void *)stackbuf, 0ULL, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_INVALID,
                           CPLUS_EXIT_TYPE_CONFUSION));

    im_check("key_null", stdlib_mem_key_current((const void *)0, 0ULL) == 0);
    im_check("key_stack",
             stdlib_mem_key_current((const void *)stackbuf, 0ULL) == 0);
    im_check("key_zero_current", stdlib_mem_key_current(p, 0ULL) == 1);
    im_check("key_match", stdlib_mem_key_current(p, tok) == 1);
    im_check("key_stale", stdlib_mem_key_current(p, tok + 1ULL) == 0);
    stdlib_mem_release(&p);
}

static void im_span_bounds_query(void) {
    Error e = Error();
    unsigned char *p = (unsigned char *)stdlib_alloc(32);
    void *h = (void *)p;
    void *other_h = (void *)0;
    const void *base = (const void *)0;
    size_t size = 0;
    unsigned long long key;
    unsigned char stackbuf[8];

    im_check("span_alloc", h != (void *)0);
    if (h == (void *)0)
        return;
    key = stdlib_mem_token(h);

    im_check("span_full", stdlib_mem_span_ok(h, 32, 0, 32) == 1);
    im_check("span_interior", stdlib_mem_span_ok(h, 32, 8, 24) == 1);
    im_check("span_off_end_zero", stdlib_mem_span_ok(h, 32, 32, 0) == 1);
    im_check("span_over_n", stdlib_mem_span_ok(h, 32, 0, 33) == 0);
    im_check("span_over_off", stdlib_mem_span_ok(h, 32, 33, 0) == 0);
    im_check("span_wrap",
             stdlib_mem_span_ok(h, 32, SIZE_MAX, (size_t)2) == 0);
    im_check("span_null_base", stdlib_mem_span_ok((const void *)0, 32, 0, 1) == 0);
    im_check("span_zero_size", stdlib_mem_span_ok(h, 0, 0, 0) == 0);

    im_check("contains_full", stdlib_mem_span_contains(h, 32, p, 32) == 1);
    im_check("contains_interior",
             stdlib_mem_span_contains(h, 32, p + 8, 24) == 1);
    im_check("contains_one_past_zero",
             stdlib_mem_span_contains(h, 32, p + 32, 0) == 1);
    im_check("contains_one_past_one",
             stdlib_mem_span_contains(h, 32, p + 32, 1) == 0);
    im_check("contains_over",
             stdlib_mem_span_contains(h, 32, p + 8, 25) == 0);
    im_check("contains_null",
             stdlib_mem_span_contains(h, 32, (const void *)0, 1) == 0);

    other_h = stdlib_alloc(8);
    im_check("contains_other_alloc", other_h != (void *)0);
    if (other_h != (void *)0) {
        if ((uintptr_t)other_h < (uintptr_t)h)
            im_check("contains_below_base",
                     stdlib_mem_span_contains(h, 32, other_h, 1) == 0);
        else
            im_check("contains_below_base",
                     stdlib_mem_span_contains(other_h, 8, h, 1) == 0);
        stdlib_mem_release(&other_h);
    }

    size = 999;
    im_check("bounds_tracked",
             stdlib_mem_bounds(h, &base, &size) == 0 && base == h && size == 32);
    base = (const void *)0;
    size = 999;
    im_check("bounds_stack",
             stdlib_mem_bounds((const void *)stackbuf, &base, &size) == -1 &&
                 base == (const void *)0 && size == 0);
    size = 999;
    im_check("bounds_null",
             stdlib_mem_bounds((const void *)0, &base, &size) == -1);
    im_check("bounds_null_outputs",
             stdlib_mem_bounds(h, (const void **)0, (size_t *)0) == -1);

    e.clear();
    im_check("query_ok", stdlib_mem_query(h, 8, 24, key, &e) == STDLIB_OK &&
                             im_err_is(&e, 0, 0, 0));
    e.clear();
    im_check("query_bounds_fail",
             stdlib_mem_query(h, 0, 33, key, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_BOUNDS, CPLUS_EXIT_BOUNDS));
    e.clear();
    im_check("query_stale_key",
             stdlib_mem_query(h, 0, 8, key + 1ULL, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_LIFECYCLE,
                           CPLUS_EXIT_USE_AFTER_FREE));
    e.clear();
    im_check("query_untracked",
             stdlib_mem_query((const void *)stackbuf, 0, 1, 0ULL, &e) ==
                     STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_INVALID,
                           CPLUS_EXIT_TYPE_CONFUSION));

    stdlib_mem_release(&h);
}

static void im_check_range(void) {
    Error e = Error();
    void *p = stdlib_alloc(16);
    unsigned char stackbuf[8];

    im_check("range_alloc", p != (void *)0);
    if (p == (void *)0)
        return;
    e.clear();
    im_check("range_ok",
             stdlib_mem_check_range(p, 0, 16, 1, &e) == STDLIB_OK &&
                 im_err_is(&e, 0, 0, 0));
    e.clear();
    im_check("range_null_dest",
             stdlib_mem_check_range((const void *)0, 0, 1, 1, &e) ==
                     STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_INVALID,
                           CPLUS_EXIT_NULL_POINTER));
    e.clear();
    im_check("range_null_src",
             stdlib_mem_check_range((const void *)0, 0, 1, 0, &e) ==
                     STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_INVALID,
                           CPLUS_EXIT_NULL_POINTER));
    e.clear();
    im_check("range_untracked",
             stdlib_mem_check_range((const void *)stackbuf, 0, 1, 1, &e) ==
                     STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_INVALID,
                           CPLUS_EXIT_TYPE_CONFUSION));
    e.clear();
    im_check("range_off_over",
             stdlib_mem_check_range(p, 17, 0, 1, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_BOUNDS, CPLUS_EXIT_BOUNDS));
    e.clear();
    im_check("range_len_over",
             stdlib_mem_check_range(p, 8, 9, 0, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_BOUNDS, CPLUS_EXIT_BOUNDS));
    e.clear();
    im_check("range_zero_len",
             stdlib_mem_check_range(p, 16, 0, 1, &e) == STDLIB_OK &&
                 im_err_is(&e, 0, 0, 0));
    stdlib_mem_release(&p);
}

static void im_guarded_ops(void) {
    Error e = Error();
    unsigned char *dst = (unsigned char *)stdlib_calloc(16, 1);
    unsigned char *src = (unsigned char *)stdlib_calloc(16, 1);
    unsigned long long dtok;
    unsigned long long stok;
    size_t i;

    im_check("ops_alloc", dst != (void *)0 && src != (void *)0);
    if (dst == (void *)0 || src == (void *)0)
        return;
    for (i = 0; i < 16; i++) {
        src[i] = (unsigned char)(0x10 + i);
        dst[i] = 0;
    }
    dtok = stdlib_mem_token((const void *)dst);
    stok = stdlib_mem_token((const void *)src);

    e.clear();
    im_check("copy_ok",
             stdlib_mem_copy(dst, 0, src, 0, 8, dtok, &e) == STDLIB_OK &&
                 im_err_is(&e, 0, 0, 0) && dst[0] == 0x10 && dst[7] == 0x17);
    e.clear();
    im_check("copy_zero_len",
             stdlib_mem_copy(dst, 0, src, 0, 0, dtok, &e) == STDLIB_OK);
    e.clear();
    im_check("copy_bounds",
             stdlib_mem_copy(dst, 8, src, 0, 9, dtok, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_BOUNDS, CPLUS_EXIT_BOUNDS));
    e.clear();
    im_check("copy_stale_token",
             stdlib_mem_copy(dst, 0, src, 0, 4, dtok + 1ULL, &e) ==
                     STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_LIFECYCLE,
                           CPLUS_EXIT_USE_AFTER_FREE));

    e.clear();
    im_check("move_ok",
             stdlib_mem_move(dst, 8, dst, 0, 8, dtok, &e) == STDLIB_OK &&
                 im_err_is(&e, 0, 0, 0) && dst[8] == 0x10 && dst[15] == 0x17);
    e.clear();
    im_check("move_bounds",
             stdlib_mem_move(dst, 0, src, 0, 17, dtok, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_BOUNDS, CPLUS_EXIT_BOUNDS));

    e.clear();
    im_check("set_ok", stdlib_mem_set(dst, 0, 0x5a, 4, dtok, &e) == STDLIB_OK &&
                           im_err_is(&e, 0, 0, 0) && dst[0] == 0x5a &&
                           dst[3] == 0x5a);
    e.clear();
    im_check("set_zero_len",
             stdlib_mem_set(dst, 16, 0x11, 0, dtok, &e) == STDLIB_OK);
    e.clear();
    im_check("set_bounds",
             stdlib_mem_set(dst, 14, 0x11, 3, dtok, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_BOUNDS, CPLUS_EXIT_BOUNDS));
    e.clear();
    im_check("set_stale_token",
             stdlib_mem_set(dst, 0, 0x11, 1, dtok + 1ULL, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_LIFECYCLE,
                           CPLUS_EXIT_USE_AFTER_FREE));

    e.clear();
    im_check("borrow_ok",
             stdlib_mem_borrow(dst, 4, 12, dtok, &e) == STDLIB_OK &&
                 im_err_is(&e, 0, 0, 0));
    e.clear();
    im_check("borrow_bounds",
             stdlib_mem_borrow(dst, 12, 5, dtok, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_BOUNDS, CPLUS_EXIT_BOUNDS));
    e.clear();
    im_check("borrow_stale_token",
             stdlib_mem_borrow(dst, 0, 4, dtok + 1ULL, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_LIFECYCLE,
                           CPLUS_EXIT_USE_AFTER_FREE));

    (void)stok;
    im_check("ops_source_untouched", im_all_byte(src, 16, 0) == 0);
    stdlib_mem_release((void **)&dst);
    stdlib_mem_release((void **)&src);
}

static void im_transfer_release(void) {
    Error e = Error();
    void *src = stdlib_alloc(24);
    void *dst = (void *)0;
    void *alias;
    unsigned long long tok;
    void *nullp = (void *)0;

    im_check("tr_alloc", src != (void *)0);
    if (src == (void *)0)
        return;
    tok = stdlib_mem_token(src);

    e.clear();
    im_check("tr_ok", stdlib_mem_transfer(&dst, &src, &e) == STDLIB_OK &&
                           im_err_is(&e, 0, 0, 0) && src == (void *)0 &&
                           dst != (void *)0);
    im_check("tr_token_stale",
             stdlib_mem_key_current(dst, tok) == 0);
    e.clear();
    im_check("tr_dst_nonnull",
             stdlib_mem_transfer(&dst, &src, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_OWNERSHIP,
                           CPLUS_EXIT_OWNERSHIP));
    e.clear();
    im_check("tr_src_null",
             stdlib_mem_transfer(&nullp, &src, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_OWNERSHIP,
                           CPLUS_EXIT_OWNERSHIP));
    e.clear();
    im_check("tr_null_handles",
             stdlib_mem_transfer((void **)0, &src, &e) == STDLIB_FAIL &&
                 im_err_is(&e, 1, STDLIB_CATEGORY_OWNERSHIP,
                           CPLUS_EXIT_OWNERSHIP));

    alias = dst;
    stdlib_mem_release(&dst);
    im_check("rel_nulls", dst == (void *)0);
    stdlib_mem_release(&dst);
    im_check("rel_repeat",
             stdlib_mem_capacity((const void *)alias) == 0);
    stdlib_mem_release((void **)0);
    im_check("rel_null_handle", 1);
}

int main(void) {
    im_capacity_count_token();
    im_check_and_key();
    im_span_bounds_query();
    im_check_range();
    im_guarded_ops();
    im_transfer_release();
    printf("INTERNAL_MEMORY %d %d\n", im_checks, im_failures);
    return im_failures == 0 ? 0 : 1;
}
