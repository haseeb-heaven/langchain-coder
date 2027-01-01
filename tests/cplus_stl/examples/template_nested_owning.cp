/* End-to-end nested owning STL container test (#260):
 * - vector<string<arena>, data_stack>
 * - vector<vector<int, stack>, arena>
 * - map<int, vector<int, stack>, arena>
 * - unordered_map<const char *, vector<int>, data_stack>
 * - Allocation-failure injection & rollback
 */
#include "stdlib/ctl/ctl.hp"
#include <stdio.h>
#include <string.h>

static vector<int, stack> *null_vec_ptr(volatile int z, vector<int, stack> *fallback) {
    return z ? fallback : (vector<int, stack> *)0;
}

int main(void) {
    error acct_err = error();
    stdlib_datastack *ds_ds = cplus_stl_ds(data_stack, &acct_err);
    stdlib_datastack *ar_ds = cplus_stl_ds(cplus_stl_policy_arena, &acct_err);
    stdlib_datastack *st_ds = cplus_stl_ds(stack, &acct_err);
    size_t ds_depth0 = cplus_stl_state_table[data_stack].depth;
    size_t ar_depth0 = cplus_stl_state_table[cplus_stl_policy_arena].depth;
    size_t st_depth0 = cplus_stl_state_table[stack].depth;
    unsigned char *ds_top0 = ds_ds->top;
    unsigned char *ar_top0 = ar_ds->top;
    unsigned char *st_top0 = st_ds->top;

    {
        /* 1. vector<string<arena>, data_stack> */
        vector<string<arena>, data_stack> vs;
        string<arena> s1 = "alpha";
        string<arena> s2 = "beta";
        string<arena> s3 = "gamma";
        if (vs.push(s1) != 0 || vs.push(s2) != 0 || vs.push(s3) != 0) return 1;
        if (vs.length() != 3u) return 2;
        {
            string<arena> g0 = vs.at(0u);
            if (strcmp(g0.c_str(), "alpha") != 0) return 3;
        }
        {
            string<arena> g2;
            g2 = vs.at(2u);
            if (strcmp(g2.c_str(), "gamma") != 0) return 4;
        }
        vs.set(1u, s3);
        {
            string<arena> g1 = vs.at(1u);
            if (strcmp(g1.c_str(), "gamma") != 0) return 5;
        }
        if (vs.erase(1u) != 0 || vs.length() != 2u) return 6;

        /* 2. vector<vector<int, stack>, arena> */
        vector<vector<int, stack>, arena> vv;
        vector<int, stack> row1;
        vector<int, stack> row2;
        row1.push(10);
        row1.push(20);
        row2.push(30);
        row2.push(40);
        row2.push(50);
        if (vv.push(row1) != 0 || vv.push(row2) != 0) return 10;
        if (vv.length() != 2u) return 11;
        {
            vector<int, stack> r0 = vv.at(0u);
            vector<int, stack> r1 = vv.at(1u);
            if (r0.length() != 2u || r1.at(2u) != 50) return 11;
        }

        /* Mutate inner vector and overwrite via set(). */
        row1.push(99);
        vv.set(0u, row1);
        {
            vector<int, stack> r0 = vv.at(0u);
            if (r0.length() != 3u || r0.at(2u) != 99) return 12;
        }

        /* Alloc failure injection on nested vector push. */
        cplus_ctl_inject_alloc_failure(1);
        if (vv.push(row2) != -1) return 13;
        cplus_ctl_inject_alloc_failure(0);
        if (vv.length() != 2u) return 14;
        {
            vector<int, stack> r1 = vv.at(1u);
            if (r1.at(1u) != 40) return 14;
        }

        /* 3. map<int, vector<int, stack>, arena> */
        map<int, vector<int, stack>, arena> mv;
        if (!mv.set(7, row1) || !mv.set(9, row2)) return 20;
        if (!mv.contains(7)) return 21;
        {
            vector<int, stack> m7 = mv.at(7);
            vector<int, stack> m9 = mv.get(9);
            if (m7.length() != 3u || m9.at(2u) != 50) return 21;
        }
        vector<int, stack> found;
        if (!mv.find(7, &found) || found.at(0u) != 10) return 22;

        /* Overwrite existing map entry cleanly. */
        if (!mv.set(7, row2)) return 23;
        {
            vector<int, stack> m7 = mv.at(7);
            if (m7.length() != 3u || m7.at(0u) != 30) return 23;
        }

        /* Alloc failure injection on map.set. */
        cplus_ctl_inject_alloc_failure(1);
        if (mv.set(11, row1) != 0) return 24;
        cplus_ctl_inject_alloc_failure(0);
        if (mv.contains(11)) return 25;

        /* 4. unordered_map<const char *, vector<int>, data_stack> */
        unordered_map<const char *, vector<int>, data_stack> umv;
        vector<int> iv;
        iv.push(101);
        iv.push(202);
        if (!umv.set("pair", iv)) return 30;
        if (!umv.contains("pair")) return 31;
        {
            vector<int> got = umv.at("pair");
            if (got.at(1u) != 202) return 31;
        }
        /* Overwrite & erase in unordered_map to exercise entry_free (#260). */
        vector<int> iv2;
        iv2.push(303);
        if (!umv.set("pair", iv2)) return 32;
        {
            vector<int> got2 = umv.at("pair");
            if (got2.length() != 1u || got2.at(0u) != 303) return 33;
        }
        if (!umv.erase("pair") || umv.contains("pair")) return 34;

        /* 5. map<int, vector<string<arena>, data_stack>, arena> deep-clone isolation */
        map<int, vector<string<arena>, data_stack>, arena> mvs;
        if (!mvs.set(1, vs)) return 35;
        vs.set(0u, s2);
        {
            vector<string<arena>, data_stack> copy_vs = mvs.at(1);
            string<arena> first_s = copy_vs.at(0u);
            if (strcmp(first_s.c_str(), "alpha") != 0) return 36;
        }

        /* 6. Issue #272 regressions:
         *    - >128 repeated set() replacements without exhausting scope depth
         *    - preserved element when clone fails under OOM
         *    - empty last()/back() fail cleanly without SIZE_MAX underflow
         *    - multi-chunk vector push/pop and erase/push invariants
         *    - map.find(NULL), {0}-init output, and OOM preservation
         *    - map.values(NULL, 0/nonzero) & partial-clone failure at every position
         */
        for (int iter = 0; iter < 200; ++iter) {
            vs.set(0u, s1);
            vs.set(0u, s3);
            vv.set(0u, row1);
            vv.set(0u, row2);
        }
        cplus_ctl_inject_alloc_failure(1);
        vs.set(0u, s2);
        cplus_ctl_inject_alloc_failure(0);
        cplus_ctl_inject_alloc_failure(1);
        vv.set(0u, row1);
        cplus_ctl_inject_alloc_failure(0);
        {
            string<arena> kept = vs.at(0u);
            vector<int, stack> kept_v = vv.at(0u);
            if (strcmp(kept.c_str(), "gamma") != 0 || kept_v.at(0u) != 30) return 37;
        }

        /* Multi-chunk push/pop/erase/push check (> 4 initial chunk capacity). */
        {
            vector<int, stack> mc;
            for (int k = 0; k < 10; ++k) {
                if (mc.push(k) != 0) return 46;
            }
            if (mc.erase(0u) != 0 || mc.push(100) != 0) return 47;
            if (mc.pop() != 100) return 48;
            for (int k = 9; k >= 1; --k) {
                if (mc.pop() != k) return 49;
            }
            if (!mc.empty()) return 50;
        }

        {
            vector<string<arena>, data_stack> empty_vs;
            int caught_last = 0;
            int caught_back = 0;
            try {
                string<arena> x = empty_vs.last();
                (void)x;
            } catch (Exception e) {
                caught_last = (e.code == CPLUS_EXIT_BOUNDS);
            }
            try {
                string<arena> y = empty_vs.back();
                (void)y;
            } catch (Exception e) {
                caught_back = (e.code == CPLUS_EXIT_BOUNDS);
            }
            if (!caught_last || !caught_back) return 38;
        }

        {
            vector<int, stack> *null_out = null_vec_ptr(0, &found);
            if (mv.find(7, null_out) != 0) return 39;

            vector<int, stack> zero_out = {0};
            if (!mv.find(7, &zero_out) || zero_out.at(0u) != 30) return 40;
            zero_out.drop();

            cplus_ctl_inject_alloc_failure(1);
            if (mv.find(7, &found) != 0) return 41;
            cplus_ctl_inject_alloc_failure(0);
            if (found.length() == 0u || found.at(0u) != 10) return 42;

            if (mv.values(null_out, 0u) != 0u) return 43;
            if (mv.values(null_out, 4u) != 0u) return 44;

            /* #272 finding 3: an indeterminate output slot must be rejected by the
             * magic tag before out->data is ever dereferenced (no UB, no crash). */
            {
                _Alignas(vector<int, stack>) unsigned char raw[
                    sizeof(vector<int, stack>)];
                vector<int, stack> *poisoned = (vector<int, stack> *)raw;
                __builtin_memset(raw, 0xAB, sizeof(raw));
                if (mv.find(7, poisoned) != 0) return 62;
            }
        }

        /* Add 3rd entry to mv and test partial-clone failure at positions 0, 1, 2. */
        if (!mv.set(12, row1)) return 51;
        {
            error be = error();
            cplus_stl_mark bmk = cplus_stl_enter(data_stack, &be);
            vector<int, stack> *b0 = (vector<int, stack> *)cplus_stl_alloc(
                data_stack, sizeof(vector<int, stack>) * 3u,
                (size_t)_Alignof(vector<int, stack>), &be);
            vector<int, stack> *b1 = (vector<int, stack> *)cplus_stl_alloc(
                data_stack, sizeof(vector<int, stack>) * 3u,
                (size_t)_Alignof(vector<int, stack>), &be);
            vector<int, stack> *b2 = (vector<int, stack> *)cplus_stl_alloc(
                data_stack, sizeof(vector<int, stack>) * 3u,
                (size_t)_Alignof(vector<int, stack>), &be);
            vector<int, stack> *bf = (vector<int, stack> *)cplus_stl_alloc(
                data_stack, sizeof(vector<int, stack>) * 3u,
                (size_t)_Alignof(vector<int, stack>), &be);
            if (!b0 || !b1 || !b2 || !bf) return 52;
            memset(b0, 0, sizeof(vector<int, stack>) * 3u);
            memset(b1, 0, sizeof(vector<int, stack>) * 3u);
            memset(b2, 0, sizeof(vector<int, stack>) * 3u);
            memset(bf, 0, sizeof(vector<int, stack>) * 3u);

            cplus_ctl_inject_alloc_failure(1);
            size_t p0 = mv.values(b0, 3u);
            cplus_ctl_inject_alloc_failure(0);
            if (p0 != 0u) return 53;

            cplus_ctl_inject_alloc_failure(3);
            size_t p1 = mv.values(b1, 3u);
            cplus_ctl_inject_alloc_failure(0);
            if (p1 != 1u || __cplus_stl_vector_int_stack_length(b1) == 0u) return 54;
            __cplus_stl_vector_int_stack_drop(b1);

            cplus_ctl_inject_alloc_failure(5);
            size_t p2 = mv.values(b2, 3u);
            cplus_ctl_inject_alloc_failure(0);
            if (p2 != 2u ||
                __cplus_stl_vector_int_stack_length(b2) == 0u ||
                __cplus_stl_vector_int_stack_length(b2 + 1) == 0u)
                return 55;
            __cplus_stl_vector_int_stack_drop(b2 + 1);
            __cplus_stl_vector_int_stack_drop(b2);

            size_t full_n = mv.values(bf, 3u);
            if (full_n != 3u) return 56;
            for (size_t i = 0u; i < full_n; ++i) {
                if (__cplus_stl_vector_int_stack_length(bf + i) == 0u) return 57;
                __cplus_stl_vector_int_stack_drop(bf + i);
            }
            cplus_stl_leave(data_stack, bmk, &be);
        }
    }

    if (cplus_stl_state_table[data_stack].depth != ds_depth0 ||
        cplus_stl_state_table[cplus_stl_policy_arena].depth != ar_depth0 ||
        cplus_stl_state_table[stack].depth != st_depth0)
        return 60;
    if (ds_ds->top != ds_top0 || ar_ds->top != ar_top0 || st_ds->top != st_top0)
        return 61;

    printf("NESTED_OWNING_OK\n");
    return 0;
}
