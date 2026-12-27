/* Task 5 Phase 3 - runtime allocation diagnostics: liveness and refusal.
 *
 * COVERAGE
 *   State/liveness (live vs retired metadata), invalid-free refusal,
 *   double-free refusal, and ownership-transfer invalidation.
 *
 * SAFETY INVARIANT
 *   A genuine second cplus_release / stdlib_release on the same raw address is
 *   fatal by design (CPLUS_EXIT_DOUBLE_FREE) and is deliberately NOT invoked.
 *   Instead this suite exercises the refusal paths that fail BEFORE any
 *   deallocation: metadata refusal on untracked/freed pointers, stdlib_realloc
 *   on an untracked pointer, release cleanup on a NULLed handle, and
 *   stdlib_transfer_ownership handle checks.  The guarded stdlib_mem_* wrapper
 *   contracts are covered by stdlib/internal_memory_test.cp.
 *   After a release, only metadata observers touch the old address; no stale
 *   pointer is ever dereferenced or passed to cplus_release.
 *
 * STRICT-SAFE PATTERNS: function-unique local prefixes, __builtin_memcpy for
 * byte copies, no variable division/modulo.
 *
 * OUTPUT: "<tag> <1|0>", final line "ALLOC_DIAG <checks> <failures>".
 */
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"

/* Deliberately untracked storage: never handed to a raw cplus_release. */
static char dl_untracked_storage[16];

static int dl_checks = 0;
static int dl_failed = 0;

static void dl_check(const char *tag, int cond) {
    dl_checks++;
    if (!cond)
        dl_failed++;
    print(tag, cond ? 1 : 0);
}

/* Public release-with-null cleanup (the guarded wrapper moved to internal
 * memory.hp scope; stdlib/internal_memory_test.cp covers it directly). */
static void dl_release_handle(void **dl_handle) {
    if (dl_handle != NULL && *dl_handle != NULL) {
        stdlib_release(*dl_handle);
        *dl_handle = NULL;
    }
}

/* ---- live -> retired metadata transition ---------------------------------- */
static void dl_live_to_dead(void) {
    void *dl_p = stdlib_alloc(24);
    void *dl_old = dl_p;
    unsigned long long dl_g = stdlib_alloc_generation(dl_p);
    size_t dl_n = 1;
    error dl_err;

    error_reset(&dl_err);
    dl_check("lv_live_state",
             dl_p != NULL && dl_g > 0 && stdlib_alloc_size(dl_p) == 24 &&
             stdlib_alloc_length(dl_p) == 24 &&
             stdlib_alloc_check_generation(dl_p, dl_g) == 1 &&
             dl_err.ok() == 1);

    stdlib_release(dl_p); /* dl_p is now stale; dl_old keeps the value only */

    error_reset(&dl_err);
    dl_check("lv_dead_state",
             stdlib_alloc_size(dl_old) == 0 &&
             stdlib_alloc_length(dl_old) == 0 &&
             stdlib_alloc_elem_size(dl_old) == 0 &&
             stdlib_alloc_generation(dl_old) == 0 &&
             stdlib_alloc_check_generation(dl_old, dl_g) == 0 &&
             stdlib_alloc_query_length(dl_old, 1, &dl_n) == -1 &&
             dl_n == 0);
}

/* ---- an address with no metadata is refused, never freed ------------------ */
static void dl_untracked_refusal(void) {
    void *dl_u = (void *)dl_untracked_storage;
    size_t dl_n = 1;
    error dl_err;
    stdlib_telemetry_stats dl_tm0;
    stdlib_telemetry_stats dl_tm1;

    stdlib_telemetry_reset();
    error_reset(&dl_err);
    dl_check("lv_untracked_metadata",
             stdlib_alloc_size(dl_u) == 0 && stdlib_alloc_generation(dl_u) == 0 &&
             stdlib_alloc_query_length(dl_u, 1, &dl_n) == -1 && dl_n == 0);

    /* stdlib_realloc checks the side table first: it refuses an untracked
     * pointer with a diagnostic and performs NO host free / reallocation. */
    stdlib_telemetry_snapshot(&dl_tm0);
    dl_check("lv_untracked_realloc_refused", stdlib_realloc(dl_u, 8) == NULL);
    stdlib_telemetry_snapshot(&dl_tm1);
    dl_check("lv_untracked_realloc_diagnosed",
             dl_tm1.invalid_ops == dl_tm0.invalid_ops + 1 &&
             dl_tm1.api_failures == dl_tm0.api_failures + 1 &&
             dl_tm1.free_count == dl_tm0.free_count &&
             stdlib_alloc_size(dl_u) == 0);
}

/* ---- idempotent cleanup: a second release cannot free twice --------------- */
static void dl_double_free_refusal(void) {
    void *dl_h = stdlib_alloc(12);
    void *dl_h_old = dl_h;
    unsigned long long dl_hg = stdlib_alloc_generation(dl_h);
    stdlib_telemetry_stats dl_tm0;
    stdlib_telemetry_stats dl_tm1;
    stdlib_telemetry_stats dl_tm2;

    stdlib_telemetry_snapshot(&dl_tm0);
    dl_release_handle(&dl_h);
    stdlib_telemetry_snapshot(&dl_tm1);
    dl_check("lv_mem_release_nulls",
             dl_h == NULL && stdlib_alloc_size(dl_h_old) == 0 &&
             stdlib_alloc_generation(dl_h_old) == 0 &&
             stdlib_alloc_check_generation(dl_h_old, dl_hg) == 0 &&
             dl_tm1.free_count == dl_tm0.free_count + 1);

    /* The NULLed handle makes repeated cleanup a true no-op. */
    dl_release_handle(&dl_h);
    dl_release_handle(&dl_h);
    stdlib_telemetry_snapshot(&dl_tm2);
    dl_check("lv_double_release_noop",
             dl_h == NULL && dl_tm2.free_count == dl_tm1.free_count &&
             dl_tm2.alloc_count == dl_tm1.alloc_count);

    /* Releasing a NULL handle directly is also explicitly a no-op. */
    stdlib_release(NULL);
    stdlib_telemetry_snapshot(&dl_tm2);
    dl_check("lv_null_release_noop", dl_tm2.free_count == dl_tm1.free_count);
}

/* ---- transfer invalidates the source token and refuses bad handles -------- */
static void dl_ownership_transfer(void) {
    void *dl_src = stdlib_alloc(40);
    void *dl_dst = NULL;
    void *dl_bad_src = (void *)dl_untracked_storage;
    unsigned long long dl_g = stdlib_alloc_generation(dl_src);
    error dl_err;

    error_reset(&dl_err);
    dl_check("lv_transfer_ok",
             stdlib_transfer_ownership(&dl_dst, &dl_src) == 0 &&
             dl_src == NULL && dl_dst != NULL && dl_err.ok() == 1 &&
             stdlib_alloc_size(dl_dst) == 40 &&
             stdlib_alloc_check_generation(dl_dst, dl_g) == 0 &&
             stdlib_alloc_generation(dl_dst) > dl_g);

    /* The pre-transfer token is stale afterwards. */
    error_reset(&dl_err);
    dl_check("lv_transfer_stale_token",
             stdlib_alloc_check_generation(dl_dst, dl_g) == 0);

    /* Bad handles are refused by the raw helper. */
    error_reset(&dl_err);
    dl_check("lv_transfer_null_handles",
             stdlib_transfer_ownership(&dl_dst, &dl_src) == -1 &&
             dl_dst != NULL && dl_src == NULL);

    {
        void *dl_d2 = NULL;
        void *dl_s2 = dl_bad_src;
        error_reset(&dl_err);
        dl_check("lv_transfer_untracked",
                 stdlib_transfer_ownership(&dl_d2, &dl_s2) == -1 &&
                 dl_d2 == NULL && dl_s2 == dl_bad_src);
    }
    {
        void *dl_self = stdlib_alloc(8);
        error_reset(&dl_err);
        dl_check("lv_transfer_self",
                 stdlib_transfer_ownership(&dl_self, &dl_self) == -1 &&
                 dl_self != NULL);
        dl_release_handle(&dl_self);
    }

    dl_release_handle(&dl_dst);
    dl_release_handle(&dl_src); /* NULL after successful transfer: no-op */
}

int main(void) {
    stdlib_telemetry_set_enabled(1);
    stdlib_alloc_fail_reset();
    stdlib_telemetry_reset();
    stdlib_set_error_callback(NULL);

    dl_live_to_dead();
    dl_untracked_refusal();
    dl_double_free_refusal();
    dl_ownership_transfer();

    dl_check("dl_terminated", 1);
    print("ALLOC_DIAG", dl_checks, dl_failed);
    return dl_failed ? 1 : 0;
}
