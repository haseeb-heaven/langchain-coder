/* Internal positive tests for the four `internal` allocation-policy helpers
 * in stdlib/alloc_policy.hp.  Living in the declaring directory (stdlib) this
 * program is allowed to call them; an application translation unit outside
 * this directory is rejected by the C+ front end.  Exercises overflow-safe
 * count*size, power-of-two rounding, word rounding, zero-size normalization
 * and their composition.  Prints "INTERNAL_ALLOC_POLICY <checks> <failures>"
 * and exits non-zero on any failed assertion. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/alloc_policy.hp"

static int ip_checks = 0;
static int ip_failed = 0;

static void ip_chk(const char *tag, int cond) {
    ip_checks++;
    if (!cond)
        ip_failed++;
    printf("%s %d\n", tag, cond ? 1 : 0);
}

static void ip_count_size(void) {
    size_t total = (size_t)0;
    size_t sentinel = (size_t)12345;

    ip_chk("cs_one_sizemax",
           stdlib_count_size_overflow((size_t)1, SIZE_MAX, &total) == 0 &&
               total == SIZE_MAX);
    ip_chk("cs_one_zero",
           stdlib_count_size_overflow((size_t)1, (size_t)0, &total) == 0 &&
               total == (size_t)0);
    ip_chk("cs_zero_count",
           stdlib_count_size_overflow((size_t)0, SIZE_MAX, &total) == 0 &&
               total == (size_t)0);
    ip_chk("cs_zero_elem",
           stdlib_count_size_overflow(SIZE_MAX, (size_t)0, &total) == 0 &&
               total == (size_t)0);
    ip_chk("cs_sizemax_x2",
           stdlib_count_size_overflow(SIZE_MAX, (size_t)2, &total) == 1 &&
               total == SIZE_MAX);
    ip_chk("cs_2_xsizemax",
           stdlib_count_size_overflow((size_t)2, SIZE_MAX, &total) == 1 &&
               total == SIZE_MAX);
    ip_chk("cs_halfplus_x2",
           stdlib_count_size_overflow((SIZE_MAX / (size_t)2) + (size_t)1,
                                      (size_t)2, &total) == 1 &&
               total == SIZE_MAX);
    ip_chk("cs_half_x2",
           stdlib_count_size_overflow(SIZE_MAX / (size_t)2, (size_t)2,
                                      &total) == 0 &&
               total == SIZE_MAX - (size_t)1);
    ip_chk("cs_max_xmax",
           stdlib_count_size_overflow(SIZE_MAX, SIZE_MAX, &total) == 1 &&
               total == SIZE_MAX);
    ip_chk("cs_quarterplus_x4",
           stdlib_count_size_overflow((SIZE_MAX / (size_t)4) + (size_t)1,
                                      (size_t)4, &total) == 1 &&
               total == SIZE_MAX);
    ip_chk("cs_quarter_x4",
           stdlib_count_size_overflow(SIZE_MAX / (size_t)4, (size_t)4,
                                      &total) == 0 &&
               total == SIZE_MAX - (size_t)3);
    ip_chk("cs_exact_4096",
           stdlib_count_size_overflow((size_t)1024, (size_t)4, &total) == 0 &&
               total == (size_t)4096);
    ip_chk("cs_exact_21",
           stdlib_count_size_overflow((size_t)3, (size_t)7, &total) == 0 &&
               total == (size_t)21);
    total = sentinel;
    ip_chk("cs_null_out",
           stdlib_count_size_overflow((size_t)3, (size_t)7, NULL) == 1 &&
               total == sentinel);
}

static void ip_round_up(void) {
    size_t out = (size_t)0;
    size_t sentinel = (size_t)12345;

    ip_chk("ru_zero",
           stdlib_size_class_round_up((size_t)0, (size_t)8, &out) == 0 &&
               out == (size_t)0);
    ip_chk("ru_one",
           stdlib_size_class_round_up((size_t)1, (size_t)8, &out) == 0 &&
               out == (size_t)8);
    ip_chk("ru_exact",
           stdlib_size_class_round_up((size_t)8, (size_t)8, &out) == 0 &&
               out == (size_t)8);
    ip_chk("ru_plus_one",
           stdlib_size_class_round_up((size_t)9, (size_t)8, &out) == 0 &&
               out == (size_t)16);
    ip_chk("ru_21_to_24",
           stdlib_size_class_round_up((size_t)21, (size_t)8, &out) == 0 &&
               out == (size_t)24);
    out = sentinel;
    ip_chk("ru_sizemax_wrap",
           stdlib_size_class_round_up(SIZE_MAX, (size_t)8, &out) == -1 &&
               out == sentinel);
    out = sentinel;
    ip_chk("ru_non_pow2",
           stdlib_size_class_round_up((size_t)17, (size_t)3, &out) == -1 &&
               out == sentinel);
    out = sentinel;
    ip_chk("ru_zero_align",
           stdlib_size_class_round_up((size_t)17, (size_t)0, &out) == -1 &&
               out == sentinel);
    out = sentinel;
    ip_chk("ru_null_out",
           stdlib_size_class_round_up((size_t)17, (size_t)8, NULL) == -1 &&
               out == sentinel);
}

static void ip_words(void) {
    size_t out = (size_t)0;
    size_t sentinel = (size_t)12345;

    ip_chk("w_zero",
           stdlib_size_class_words((size_t)0, &out) == 0 && out == (size_t)0);
    ip_chk("w_one",
           stdlib_size_class_words((size_t)1, &out) == 0 && out == (size_t)1);
    ip_chk("w_exact_word",
           stdlib_size_class_words(sizeof(uintptr_t), &out) == 0 &&
               out == (size_t)1);
    ip_chk("w_word_plus_one",
           stdlib_size_class_words(sizeof(uintptr_t) + (size_t)1, &out) == 0 &&
               out == (size_t)2);
    out = sentinel;
    ip_chk("w_sizemax_wrap",
           stdlib_size_class_words(SIZE_MAX, &out) == -1 && out == sentinel);
    ip_chk("w_null_out", stdlib_size_class_words((size_t)1, NULL) == -1);
}

static void ip_normalize(void) {
    size_t out = (size_t)0;
    size_t sentinel = (size_t)12345;

    ip_chk("nz_zero_ptr",
           stdlib_size_normalize_zero((size_t)0, sizeof(void *), &out) == 0 &&
               out == sizeof(void *));
    ip_chk("nz_zero_one",
           stdlib_size_normalize_zero((size_t)0, (size_t)1, &out) == 0 &&
               out == (size_t)1);
    ip_chk("nz_keep",
           stdlib_size_normalize_zero((size_t)7, sizeof(void *), &out) == 0 &&
               out == (size_t)7);
    ip_chk("nz_max_keep",
           stdlib_size_normalize_zero(SIZE_MAX, (size_t)1, &out) == 0 &&
               out == SIZE_MAX);
    out = sentinel;
    ip_chk("nz_null_out",
           stdlib_size_normalize_zero((size_t)0, (size_t)1, NULL) == -1 &&
               out == sentinel);
}

static void ip_pipeline(void) {
    size_t total = (size_t)0;
    size_t norm = (size_t)0;
    size_t words = (size_t)0;
    size_t padded = (size_t)0;
    size_t out = (size_t)0;
    size_t bad = (SIZE_MAX / (size_t)4) + (size_t)1;
    size_t sentinel = (size_t)12345;

    ip_chk("pipe_reject_before_rounding",
           stdlib_count_size_overflow(bad, (size_t)4, &total) == 1 &&
               total == SIZE_MAX);
    ip_chk("pipe_total",
           stdlib_count_size_overflow((size_t)3, (size_t)7, &total) == 0 &&
               total == (size_t)21);
    ip_chk("pipe_norm",
           stdlib_size_normalize_zero(total, sizeof(void *), &norm) == 0 &&
               norm == (size_t)21);
    ip_chk("pipe_words",
           stdlib_size_class_words(norm, &words) == 0 && words == (size_t)3);
    ip_chk("pipe_word_bytes",
           stdlib_size_class_round_up(words * sizeof(uintptr_t),
                                      sizeof(uintptr_t), &padded) == 0 &&
               padded == (size_t)3 * sizeof(uintptr_t));
    ip_chk("pipe_align8",
           stdlib_size_class_round_up(padded, (size_t)8, &out) == 0 &&
               out == padded);
    ip_chk("pipe_boundary_total",
           stdlib_count_size_overflow(SIZE_MAX / (size_t)2, (size_t)2,
                                      &total) == 0 &&
               total == SIZE_MAX - (size_t)1);
    words = sentinel;
    ip_chk("pipe_boundary_words",
           stdlib_size_class_words(total, &words) == -1 && words == sentinel);
}

int main(void) {
    ip_count_size();
    ip_round_up();
    ip_words();
    ip_normalize();
    ip_pipeline();
    printf("INTERNAL_ALLOC_POLICY %d %d\n", ip_checks, ip_failed);
    return ip_failed == 0 ? 0 : 1;
}
