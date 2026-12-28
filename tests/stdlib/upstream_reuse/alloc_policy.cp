/* Self-checking tests for the public alignment and checked-arithmetic
 * helpers used by stdlib/alloc_policy.hp and stdlib/advanced_types.hp.  The
 * four internal allocation-policy helpers are covered by
 * stdlib/internal_alloc_policy_test.cp (same-directory internal scope).
 *
 * All values are computed from SIZE_MAX / sizeof(uintptr_t); no memory is
 * allocated and no system limit is exhausted.  Each check prints "<tag> <0|1>"
 * and the program prints "ALLOC_POLICY <checks>" /
 * "ALLOC_POLICY_FAILURES <failures>" and exits non-zero on any failure.
 *
 * NOTE: tests/stdlib/run_stdlib_tests.sh only globs top-level .cp tests, so
 * this subdirectory test is built and run explicitly (see alloc_policy_NOTES.md).
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/advanced_types.hp"
#include "stdlib/alloc_policy.hp"

static int ap_checks = 0;
static int ap_failed = 0;

static void ap_chk(const char *tag, int cond) {
    ap_checks++;
    if (!cond)
        ap_failed++;
    print(tag, cond ? 1 : 0);
}

/* Alignment vocabulary: the power-of-two predicate, up/down rounding and the
 * aligned test all share one definition of a valid alignment. */
static void ap_align(void) {
    size_t out = (size_t)0;
    size_t sentinel = (size_t)12345;

    ap_chk("apow2_one", stdlib_align_is_power_of_two((size_t)1) == 1);
    ap_chk("apow2_two", stdlib_align_is_power_of_two((size_t)2) == 1);
    ap_chk("apow2_64", stdlib_align_is_power_of_two((size_t)64) == 1);
    ap_chk("apow2_zero", stdlib_align_is_power_of_two((size_t)0) == 0);
    ap_chk("apow2_three", stdlib_align_is_power_of_two((size_t)3) == 0);
    ap_chk("apow2_48", stdlib_align_is_power_of_two((size_t)48) == 0);

    ap_chk("aligned_16_8", stdlib_is_aligned((size_t)16, (size_t)8) == 1);
    ap_chk("aligned_0_8", stdlib_is_aligned((size_t)0, (size_t)8) == 1);
    ap_chk("aligned_17_8", stdlib_is_aligned((size_t)17, (size_t)8) == 0);
    ap_chk("aligned_16_3", stdlib_is_aligned((size_t)16, (size_t)3) == 0);

    ap_chk("au_zero",
           stdlib_align_up((size_t)0, (size_t)8, &out) == 0 &&
               out == (size_t)0);
    ap_chk("au_21_to_24",
           stdlib_align_up((size_t)21, (size_t)8, &out) == 0 &&
               out == (size_t)24);
    ap_chk("au_exact",
           stdlib_align_up((size_t)24, (size_t)8, &out) == 0 &&
               out == (size_t)24);
    out = sentinel;
    ap_chk("au_wrap",
           stdlib_align_up(SIZE_MAX, (size_t)8, &out) == -1 &&
               out == sentinel);
    out = sentinel;
    ap_chk("au_non_pow2",
           stdlib_align_up((size_t)21, (size_t)3, &out) == -1 &&
               out == sentinel);
    out = sentinel;
    ap_chk("au_zero_align",
           stdlib_align_up((size_t)21, (size_t)0, &out) == -1 &&
               out == sentinel);
    out = sentinel;
    ap_chk("au_null_out",
           stdlib_align_up((size_t)21, (size_t)8, NULL) == -1 &&
               out == sentinel);

    ap_chk("ad_21_to_16",
           stdlib_align_down((size_t)21, (size_t)8, &out) == 0 &&
               out == (size_t)16);
    ap_chk("ad_exact",
           stdlib_align_down((size_t)24, (size_t)8, &out) == 0 &&
               out == (size_t)24);
    ap_chk("ad_zero",
           stdlib_align_down((size_t)0, (size_t)8, &out) == 0 &&
               out == (size_t)0);
    out = sentinel;
    ap_chk("ad_non_pow2",
           stdlib_align_down((size_t)21, (size_t)3, &out) == -1 &&
               out == sentinel);
    out = sentinel;
    ap_chk("ad_null_out",
           stdlib_align_down((size_t)21, (size_t)8, NULL) == -1 &&
               out == sentinel);
}

/* Checked integer arithmetic from stdlib/advanced_types.hp: every helper must
 * report overflow instead of wrapping, leave the out value untouched on
 * rejection is NOT promised (the builtin writes the wrapped value), so these
 * checks only assert the return code and a success-path value. */
static void ap_checked_arith(void) {
    int32 i32 = 0;
    uint32 u32 = 0;
    int64 i64 = 0;
    uint64 u64 = 0;
    uint64 two32 = (uint64)4294967296u;

    ap_chk("ca_i32_add_ok", int32_add_checked(2, 3, &i32) == 1 && i32 == 5);
    ap_chk("ca_i32_add_ovf",
           int32_add_checked(INT32_MAX, 1, &i32) == 0);
    ap_chk("ca_i32_sub_ok", int32_sub_checked(5, 3, &i32) == 1 && i32 == 2);
    ap_chk("ca_i32_sub_ovf",
           int32_sub_checked(INT32_MIN, 1, &i32) == 0);
    ap_chk("ca_i32_mul_ok", int32_mul_checked(1000, 1000, &i32) == 1 &&
                               i32 == 1000000);
    ap_chk("ca_i32_mul_ovf",
           int32_mul_checked(INT32_MAX, 2, &i32) == 0);
    ap_chk("ca_i32_null", int32_add_checked(1, 2, NULL) == 0);

    ap_chk("ca_u32_add_ok", uint32_add_checked(2u, 3u, &u32) == 1 &&
                                u32 == 5u);
    ap_chk("ca_u32_add_ovf",
           uint32_add_checked(UINT32_MAX, 1u, &u32) == 0);
    ap_chk("ca_u32_sub_ok", uint32_sub_checked(5u, 3u, &u32) == 1 &&
                                u32 == 2u);
    ap_chk("ca_u32_sub_ovf", uint32_sub_checked(0u, 1u, &u32) == 0);
    ap_chk("ca_u32_mul_ok", uint32_mul_checked(65535u, 65535u, &u32) == 1 &&
                                u32 == 4294836225u);
    ap_chk("ca_u32_mul_ovf",
           uint32_mul_checked(65536u, 65536u, &u32) == 0);
    ap_chk("ca_u32_null", uint32_mul_checked(2u, 3u, NULL) == 0);

    ap_chk("ca_i64_add_ok", int64_add_checked(2, 3, &i64) == 1 && i64 == 5);
    ap_chk("ca_i64_add_ovf",
           int64_add_checked(INT64_MAX, 1, &i64) == 0);
    ap_chk("ca_i64_sub_ok", int64_sub_checked(5, 3, &i64) == 1 && i64 == 2);
    ap_chk("ca_i64_sub_ovf",
           int64_sub_checked(INT64_MIN, 1, &i64) == 0);
    ap_chk("ca_i64_mul_ok", int64_mul_checked(1000000, 1000000, &i64) == 1 &&
                                i64 == 1000000000000);
    ap_chk("ca_i64_mul_ovf",
           int64_mul_checked(INT64_MAX, 2, &i64) == 0);
    ap_chk("ca_i64_null", int64_sub_checked(1, 2, NULL) == 0);

    ap_chk("ca_u64_add_ok", uint64_add_checked(2u, 3u, &u64) == 1 &&
                                u64 == 5u);
    ap_chk("ca_u64_add_ovf",
           uint64_add_checked(UINT64_MAX, 1u, &u64) == 0);
    ap_chk("ca_u64_sub_ok", uint64_sub_checked(5u, 3u, &u64) == 1 &&
                                u64 == 2u);
    ap_chk("ca_u64_sub_ovf", uint64_sub_checked(0u, 1u, &u64) == 0);
    ap_chk("ca_u64_mul_ok", uint64_mul_checked(1000000u, 1000000u, &u64) == 1 &&
                                u64 == 1000000000000u);
    ap_chk("ca_u64_mul_ovf", uint64_mul_checked(two32, two32, &u64) == 0);
    ap_chk("ca_u64_null", uint64_add_checked(2u, 3u, NULL) == 0);
}

int main(void) {
    ap_align();
    ap_checked_arith();
    print("ALLOC_POLICY", ap_checks);
    print("ALLOC_POLICY_FAILURES", ap_failed);
    return ap_failed == 0 ? 0 : 1;
}
