/* Regression coverage for nested container ownership and construction/
 * mutation/destruction stress loops with leak accounting.
 *
 * Proves (with positive and negative checks):
 *   - Vec(string) owns each element string and releases every element once
 *     (telemetry alloc_count == free_count, no double free)
 *   - vector_string owns no heap and survives clear/reuse
 *   - 100 construct/mutate/destroy rounds across vector/string/collections
 *     leave no live allocations
 *   - injected allocation failures inside a stress round leak nothing and
 *     the next clean round succeeds
 */
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/vector.hp"
#include "stdlib/string.hp"
#include "stdlib/collections.hp"
#include "stdlib/vector_string.hp"

VEC_DEFINE(string, VEC_STRING_DROP)

static int hn_checks = 0;
static int hn_failures = 0;

static void hn_ck(const char *tag, int cond) {
    hn_checks++;
    if (!cond)
        hn_failures++;
    printf("%s %d\n", tag, cond ? 1 : 0);
}

static long long hn_live(void) {
    stdlib_telemetry_stats tm;
    stdlib_telemetry_snapshot(&tm);
    return (long long)tm.alloc_count - (long long)tm.free_count;
}

static void hn_nested_vec_string(void) {
    int i;
    long long before;
    long long after;
    string seen;

    stdlib_telemetry_reset();
    before = hn_live();
    {
        Vec(string) v = Vec_init(string);
        vec_owner guard = Vec_guard(string, v);
        hn_ck("nested_init_empty", v.used == 0u && v.space == 0u);
        for (i = 0; i < 8; i++) {
            string s = string("item-abcdefgh");
            hn_ck("nested_push", Vec_push(string, &v, cplus_move(s)) == 0);
        }
        hn_ck("nested_size", v.used == 8u);
        hn_ck("nested_get", Vec_get(string, &v, 7u, &seen) == 0 &&
                                seen.equals("item-abcdefgh"));
        cplus_zero(&seen, sizeof(seen));
        {
            string *slot = &v.items[3];
            hn_ck("nested_mutate", slot->append("!") == 0 &&
                                       slot->equals("item-abcdefgh!"));
        }
    }
    after = hn_live();
    hn_ck("nested_balanced", after == before);
}

static void hn_vector_string(void) {
    long long before;
    long long after;

    stdlib_telemetry_reset();
    before = hn_live();
    {
        string text = string("  alpha beta gamma  delta  ");
        vector_string words = text.split_whitespace();
        string wfirst;
        string wlast;
        string woob;
        hn_ck("vs_words", words.size() == 4u);
        wfirst = words.first();
        wlast = words.last();
        woob = words.at(9u);
        hn_ck("vs_first_value", wfirst.equals("alpha"));
        hn_ck("vs_last_value", wlast.equals("delta"));
        hn_ck("vs_oob_empty", woob.size() == 0u);
        words.clear();
        hn_ck("vs_after_clear", words.size() == 0u && words.is_empty() == 1);
        hn_ck("vs_reuse", words.push_back("x") == 0 && words.size() == 1u);
    }
    after = hn_live();
    hn_ck("vs_balanced", after == before);
}

static void hn_stress_round(int round) {
    vector v = vector();
    string s = string("seed");
    strmap sm = strmap();
    intmap im = intmap();
    intset is = intset();
    deque dq = deque();
    list ls = list();
    stack st = stack();
    queue qu = queue();
    char key[24];
    int i;

    for (i = 0; i < 12; i++) {
        if (v.push_back(round * 100 + i) != 0)
            hn_failures++;
        if (i < 6)
            if (s.append("x") != 0)
                hn_failures++;
        snprintf(key, sizeof(key), "k%d-%d", round, i);
        if (sm.put(key, i) != 0)
            hn_failures++;
        if (im.put(i, round) != 0)
            hn_failures++;
        if (is.insert(i * 2) != 0)
            hn_failures++;
        if (dq.push_back(i) != 0)
            hn_failures++;
        if (dq.push_front(-i) != 0)
            hn_failures++;
        if (ls.push_back(i) != 0)
            hn_failures++;
        if (st.push(i) != 0)
            hn_failures++;
        if (qu.push(i) != 0)
            hn_failures++;
    }
    hn_ck("stress_vec_size", v.size() == 12u);
    hn_ck("stress_str_size", s.size() == 10u);
    hn_ck("stress_map_size", sm.size() == 12u && im.size() == 12u &&
                                 is.size() == 12u);
    v.clear();
    s.clear();
    sm.clear();
    im.clear();
    is.clear();
    dq.clear();
    ls.clear();
    st.clear();
    qu.clear();
    hn_ck("stress_cleared", v.size() == 0u && s.size() == 0u &&
                                sm.size() == 0u && im.size() == 0u &&
                                is.size() == 0u && dq.size() == 0u &&
                                ls.size() == 0u && st.size() == 0u &&
                                qu.size() == 0u);
    if (v.push_back(1) != 0 || s.append("z") != 0)
        hn_failures++;
}

static void hn_stress_loops(void) {
    int round;
    long long before;
    long long after;

    stdlib_telemetry_reset();
    before = hn_live();
    for (round = 0; round < 100; round++)
        hn_stress_round(round);
    after = hn_live();
    hn_ck("stress_100_rounds_balanced", after == before);
}

static void hn_failure_round(void) {
    int n;
    long long before;
    long long after;

    stdlib_telemetry_reset();
    before = hn_live();
    for (n = 1; n <= 6; n++) {
        vector v = vector();
        strmap sm = strmap();
        string s = string("base");
        int i;
        stdlib_alloc_fail_at(n);
        for (i = 0; i < 10; i++) {
            (void)v.push_back(i);
            (void)s.append("ab");
            if (i == 0)
                (void)sm.put("key", i);
        }
        stdlib_alloc_fail_reset();
        /* Container destructors must release everything that did succeed. */
    }
    after = hn_live();
    hn_ck("failure_rounds_no_leak", after == before);
    /* A clean round after the injected failures still works. */
    {
        vector v = vector();
        int ok = 1;
        for (n = 0; n < 20; n++)
            if (v.push_back(n) != 0)
                ok = 0;
        hn_ck("failure_round_recover", ok == 1 && v.size() == 20u);
    }
    hn_ck("failure_round_balanced", hn_live() == before);
}

int main(void) {
    stdlib_telemetry_set_enabled(1);
    stdlib_alloc_fail_reset();

    hn_nested_vec_string();
    hn_vector_string();
    hn_stress_loops();
    hn_failure_round();

    printf("HARDENING_NESTED_STRESS %d %d\n", hn_checks, hn_failures);
    return hn_failures == 0 ? 0 : 1;
}
