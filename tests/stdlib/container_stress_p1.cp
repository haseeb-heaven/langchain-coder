/* P1 hobby-readiness regression: stdlib container stability under stress.
 * Covers growth and reallocation, view invalidation, and clear/reuse for
 * vector, string, intmap and strmap. */
#include "cplus/cplus.h"
#include "stdlib/vector.hp"
#include "stdlib/string.hp"
#include "stdlib/collections.hp"

int main(void) {
    int failures = 0;
    int i;

    {
        vector v = vector();
        slice s;
        long long sum = 0;
        int value = 0;
        for (i = 0; i < 100000; i++) {
            if (v.push_back(i) != 0) {
                failures++;
                break;
            }
            sum += (long long)i;
        }
        if (v.size() != 100000u || sum != 4999950000LL) failures++;
        if (v.at_checked(0u, &value) != 0 || value != 0) failures++;
        if (v.at_checked(99999u, &value) != 0 || value != 99999) failures++;
        s = v.view();
        if (s.stale() || !s.valid() || s.size() != 100000u) failures++;
        if (v.reserve(200000u) != 0) failures++;
        if (!s.stale() || s.valid() || s.data() != (int *)0) failures++;
        v.clear();
        if (v.size() != 0u) failures++;
        for (i = 0; i < 50000; i++) {
            if (v.push_back(i * 3) != 0) {
                failures++;
                break;
            }
        }
        sum = 0;
        for (i = 0; i < 50000; i++) {
            if (v.at_checked((size_t)i, &value) != 0) {
                failures++;
                break;
            }
            sum += (long long)value;
        }
        if (sum != 3LL * 49999LL * 50000LL / 2LL) failures++;
        s = v.view();
        v.clear();
        if (!s.stale()) failures++;
        v.drop();
        println("P1_VEC fails", failures);
    }

    {
        string text = string("");
        string_view view_before;
        string_view view_after;
        for (i = 0; i < 20000; i++) {
            if (text.push_back('a') != 0) {
                failures++;
                break;
            }
        }
        if (text.size() != 20000u) failures++;
        view_before = text.to_view();
        if (!view_before.is_live() || view_before.size() != 20000u) failures++;
        if (text.reserve(50000u) != 0) failures++;
        if (view_before.is_live()) failures++;
        if (text.append("tail") != 0) failures++;
        if (text.size() != 20004u) failures++;
        text.clear();
        view_after = text.to_view();
        if (text.size() != 0u || view_after.size() != 0u) failures++;
        if (!view_after.is_live()) failures++;
        for (i = 0; i < 5000; i++) {
            if (text.push_back('b') != 0) {
                failures++;
                break;
            }
        }
        if (text.size() != 5000u || !view_after.is_live()) failures++;
        if (view_after.data() == (const char *)0) failures++;
        text.drop();
        if (view_after.is_live()) failures++;
        println("P1_STRING fails", failures);
    }

    {
        intmap m = intmap();
        strmap sm = strmap();
        char key[32];
        int found = 0;
        int value = 0;
        for (i = 0; i < 10000; i++) {
            if (m.put(i, i * 2) != 0) {
                failures++;
                break;
            }
        }
        if (m.size() != 10000u) failures++;
        for (i = 0; i < 10000; i += 2) {
            if (m.remove(i) != 0) {
                failures++;
                break;
            }
        }
        if (m.size() != 5000u) failures++;
        for (i = 1; i < 10000; i += 2) {
            if (m.get(i, &value) != 0 || value != i * 2) {
                failures++;
                break;
            }
        }
        m.clear();
        if (m.size() != 0u) failures++;
        for (i = 0; i < 3000; i++) {
            if (m.put(i, i + 7) != 0) {
                failures++;
                break;
            }
        }
        if (m.get(2999, &value) != 0 || value != 3006) failures++;

        for (i = 0; i < 2000; i++) {
            snprintf(key, sizeof(key), "key-%d", i);
            if (sm.put(key, i) != 0) {
                failures++;
                break;
            }
        }
        if (sm.size() != 2000u) failures++;
        if (sm.get("key-1999", &value) != 0 || value != 1999) failures++;
        for (i = 0; i < 2000; i += 3) {
            snprintf(key, sizeof(key), "key-%d", i);
            if (sm.remove(key) != 0) {
                failures++;
                break;
            }
        }
        if (sm.contains("key-1") != 1) failures++;
        if (sm.contains("key-3") != 0) failures++;
        sm.clear();
        for (i = 0; i < 500; i++) {
            snprintf(key, sizeof(key), "again-%d", i);
            if (sm.put(key, i) != 0) {
                failures++;
                break;
            }
        }
        found = sm.get("again-499", &value) == 0 && value == 499 ? 1 : 0;
        println("P1_MAP fails", failures);
        if (found != 1) failures++;
        m.drop();
        sm.drop();
    }

    println("P1_CONTAINERS", failures);
    return failures == 0 ? 0 : 1;
}
