/* Construction / mutation / destruction stress for sanitizer builds.
 *
 * Repeatedly builds and tears down nested owning containers (Vec(string) with
 * heap string elements, vector_string, string, and the collections) while
 * proving telemetry balance and exercising allocation-failure injection.
 * Bounded and deterministic; intended to run under UBSan and ASan.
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

static int hs_checks = 0;
static int hs_failures = 0;

static void hs_ck(const char *tag, int cond) {
    hs_checks++;
    if (!cond)
        hs_failures++;
    printf("%s %d\n", tag, cond ? 1 : 0);
}

static long long hs_live(void) {
    stdlib_telemetry_stats tm;
    stdlib_telemetry_snapshot(&tm);
    return (long long)tm.alloc_count - (long long)tm.free_count;
}

static void hs_nested_round(int round) {
    int i;
    string seen;

    {
        Vec(string) v = Vec_init(string);
        vec_owner guard = Vec_guard(string, v);
        for (i = 0; i < 6; i++) {
            string s = string("item-value");
            if (Vec_push(string, &v, cplus_move(s)) != 0)
                hs_failures++;
        }
        if (v.used != 6u)
            hs_failures++;
        if (Vec_get(string, &v, 0u, &seen) == 0 && !seen.equals("item-value"))
            hs_failures++;
        cplus_zero(&seen, sizeof(seen));
        {
            string *slot = &v.items[2];
            if (v.used > 0u && slot->append("!") != 0)
                hs_failures++;
        }
        (void)round;
    }
}

static void hs_string_round(int round) {
    string s = string("base");
    int i;

    for (i = 0; i < 8; i++) {
        if (s.append("-chunk") != 0)
            hs_failures++;
        if ((i % 3) == 0) {
            if (s.replace("chunk", "C") < 0)
                hs_failures++;
        }
    }
    if (s.size() == 0u || !s.contains("base"))
        hs_failures++;
    s.clear();
    if (s.append("reset") != 0 || !s.equals("reset"))
        hs_failures++;
    (void)round;
}

static void hs_collections_round(int round) {
    vector v = vector();
    strmap sm = strmap();
    intmap im = intmap();
    intset is = intset();
    deque dq = deque();
    list ls = list();
    stack st = stack();
    queue qu = queue();
    char key[24];
    int i;

    for (i = 0; i < 16; i++) {
        if (v.push_back(i + round) != 0)
            hs_failures++;
        snprintf(key, sizeof(key), "key-%d", i);
        if (sm.put(key, i) != 0)
            hs_failures++;
        if (im.put(i, i * 2) != 0)
            hs_failures++;
        if (is.insert(i) != 0)
            hs_failures++;
        if (dq.push_back(i) != 0 || dq.push_front(i) != 0)
            hs_failures++;
        if (ls.push_back(i) != 0 || ls.push_front(i) != 0)
            hs_failures++;
        if (st.push(i) != 0 || qu.push(i) != 0)
            hs_failures++;
    }
    if (v.size() != 16u || sm.size() != 16u || im.size() != 16u ||
        is.size() != 16u)
        hs_failures++;
    /* Mutate: remove half, verify sizes. */
    for (i = 0; i < 8; i++) {
        snprintf(key, sizeof(key), "key-%d", i);
        if (sm.remove(key) != 0)
            hs_failures++;
        if (im.remove(i) != 0)
            hs_failures++;
        if (is.remove(i) != 0)
            hs_failures++;
    }
    if (sm.size() != 8u || im.size() != 8u || is.size() != 8u)
        hs_failures++;
    v.clear();
    sm.clear();
    im.clear();
    is.clear();
    dq.clear();
    ls.clear();
    st.clear();
    qu.clear();
    if (v.size() != 0u || sm.size() != 0u || dq.size() != 0u ||
        ls.size() != 0u || st.size() != 0u || qu.size() != 0u)
        hs_failures++;
}

static void hs_stress_loops(void) {
    int round;
    long long before;

    stdlib_telemetry_reset();
    before = hs_live();
    for (round = 0; round < 150; round++)
        hs_nested_round(round);
    hs_ck("nested_150_rounds_balanced", hs_live() == before);

    for (round = 0; round < 150; round++)
        hs_string_round(round);
    hs_ck("string_150_rounds_balanced", hs_live() == before);

    for (round = 0; round < 80; round++)
        hs_collections_round(round);
    hs_ck("collections_80_rounds_balanced", hs_live() == before);
}

static void hs_failure_rounds(void) {
    int attempt;
    long long before;

    stdlib_telemetry_reset();
    before = hs_live();
    for (attempt = 1; attempt <= 8; attempt++) {
        vector v = vector();
        string s = string("f");
        strmap sm = strmap();
        int i;
        stdlib_alloc_fail_at(attempt);
        for (i = 0; i < 12; i++) {
            (void)v.push_back(i);
            (void)s.append("x");
            if (i == 0) {
                char key[4];
                key[0] = 'k';
                key[1] = '0';
                key[2] = '\0';
                (void)sm.put(key, i);
            }
        }
        stdlib_alloc_fail_reset();
    }
    hs_ck("failure_rounds_no_leak", hs_live() == before);
    {
        vector v = vector();
        int i;
        int ok = 1;
        for (i = 0; i < 16; i++)
            if (v.push_back(i) != 0)
                ok = 0;
        hs_ck("failure_recover", ok == 1 && v.size() == 16u);
    }
    hs_ck("failure_recover_balanced", hs_live() == before);
}

int main(void) {
    stdlib_telemetry_set_enabled(1);
    stdlib_alloc_fail_reset();

    hs_stress_loops();
    hs_failure_rounds();

    printf("HARDENING_SANITIZER_STRESS %d %d\n", hs_checks, hs_failures);
    return hs_failures == 0 ? 0 : 1;
}
