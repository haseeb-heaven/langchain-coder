/* Iterator layer (stdlib/iterator.hp) and algorithm layer
 * (stdlib/algorithm.hp): checks every public iterator operation and every
 * algorithm against a hand-computed expectation.
 *
 * The four iterator kinds (iterator, reverse_iterator, const_iterator, const_reverse_iterator) are exercised through
 * their full method set; the algorithms are exercised on sorted, unsorted,
 * duplicate-heavy and empty inputs. */
#include <stdio.h>
#include "stdlib/iterator.hp"
#include "stdlib/algorithm.hp"

static int is_even(int x) { return (x % 2) == 0; }
static int is_negative(int x) { return x < 0; }
static int twice(int x) { return x * 2; }
static void add_ten(int *p) { *p = *p + 10; }

static void print_range(const char *tag, int *first, int *last) {
    int *p = first;
    printf("%s", tag);
    while (p != last) {
        printf(" %d", *p);
        p++;
    }
    printf("\n");
}

int main(void) {
    int a[6] = {4, 2, 2, 8, 6, 4};
    int b[6] = {0, 0, 0, 0, 0, 0};
    int c[6] = {1, 1, 2, 2, 3, 9};
    int d[6] = {2, 2, 2, 3, 3, 4};
    int out[16] = {0};
    int *e;
    double reals[4] = {2.5, 0.5, 3.5, 1.5};
    int i;
    int fails = 0;

    /* ---- forward iterator ------------------------------------------------ */
    {
        iterator<int> it = iterator<int>(a, a + 6);
        int v = 0;
        int sum = 0;
        int steps = 0;
        if (!it.at_begin()) fails++;
        if (it.done()) fails++;
        if (it.size() != 6u) fails++;
        if (it.position() != 0u) fails++;
        if (it.remaining() != 6u) fails++;
        if (it.category() != (int)STDLIB_ITER_RANDOM_ACCESS) fails++;
        if (it.address() != a) fails++;
        if (it.get(&v) != 0 || v != 4) fails++;
        if (it.value() != 4) fails++;
        if (it.set(40) != 0 || a[0] != 40) fails++;
        while (!it.done()) {
            if (it.get(&v) == 0) sum += v;
            steps++;
            if (!it.next() && !it.done()) fails++;
        }
        if (steps != 6 || sum != 40 + 2 + 2 + 8 + 6 + 4) fails++;
        if (it.get(&v) != -1) fails++;
        if (it.value() != 0) fails++;
        if (a[0] != 40) fails++;
        a[0] = 4;
        it = iterator<int>(a, a + 6);
        if (it.advance(3) != 0 || it.position() != 3u) fails++;
        if (it.prev() != 1 || it.position() != 2u) fails++;
        if (it.advance(-2) != 0 || it.position() != 0u) fails++;
        if (it.advance(9) != -1) fails++;
        if (it.advance(-1) != -1) fails++;
        if (it.prev() != 0) fails++;
        if (it.category() != (int)STDLIB_ITER_RANDOM_ACCESS) fails++;
    }

    /* ---- iterator comparison and arithmetic ------------------------------ */
    {
        iterator<int> p = iterator<int>(a, a + 6);
        iterator<int> q = iterator<int>(a, a + 6);
        if (!iterator_equals<int>(p, q)) fails++;
        if (iterator_less<int>(p, q)) fails++;
        if (iterator_less<int>(q, p)) fails++;
        q.advance(2);
        if (iterator_equals<int>(p, q)) fails++;
        if (!iterator_less<int>(p, q)) fails++;
        if (iterator_distance<int>(p, q) != 2) fails++;
        if (iterator_distance<int>(q, p) != -2) fails++;
    }

    /* ---- reverse iterator ------------------------------------------------ */
    {
        reverse_iterator<int> r = reverse_iterator<int>(a, a + 6);
        int v = 0;
        int sum = 0;
        if (r.done()) fails++;
        if (!r.at_begin()) fails++;
        if (r.size() != 6u) fails++;
        if (r.position() != 0u) fails++;
        if (r.remaining() != 6u) fails++;
        if (r.category() != (int)STDLIB_ITER_RANDOM_ACCESS) fails++;
        if (r.address() != a + 5) fails++;
        if (r.get(&v) != 0 || v != 4) fails++;
        if (r.value() != 4) fails++;
        if (r.set(44) != 0 || a[5] != 44) fails++;
        a[5] = 4;
        while (!r.done()) {
            if (r.get(&v) == 0) sum += v;
            r.next();
        }
        if (sum != 4 + 6 + 8 + 2 + 2 + 4) fails++;
        if (r.get(&v) != -1) fails++;
        if (r.address() != (int *)0) fails++;
        if (r.value() != 0) fails++;
        r = reverse_iterator<int>(a, a + 6);
        if (r.advance(2) != 0 || r.position() != 2u) fails++;
        if (r.prev() != 1 || r.position() != 1u) fails++;
        if (r.advance(-1) != 0 || r.position() != 0u) fails++;
        if (r.advance(9) != -1) fails++;
        if (r.next() != 1) fails++;
        if (r.prev() != 1) fails++;
        r = reverse_iterator<int>(a, a + 6);
        reverse_iterator<int> r2 = reverse_iterator<int>(a, a + 6);
        reverse_iterator<int> r3 = reverse_iterator<int>(a + 2, a + 6);
        if (!reverse_iterator_equals<int>(r, r2)) fails++;
        r3.advance(2);
        if (reverse_iterator_equals<int>(r, r3)) fails++;
        if (reverse_iterator_distance<int>(r, r3) != -2) fails++;
    }

    /* ---- const iterators -------------------------------------------------- */
    {
        const int *ca = a;
        const_iterator<int> ci = const_iterator<int>(ca, ca + 6);
        const_reverse_iterator<int> cr = const_reverse_iterator<int>(ca, ca + 6);
        int v = 0;
        if (ci.done()) fails++;
        if (!ci.at_begin()) fails++;
        if (ci.size() != 6u) fails++;
        if (ci.position() != 0u) fails++;
        if (ci.remaining() != 6u) fails++;
        if (ci.category() != (int)STDLIB_ITER_RANDOM_ACCESS) fails++;
        if (ci.address() != ca) fails++;
        if (ci.get(&v) != 0 || v != 4) fails++;
        if (ci.value() != 4) fails++;
        if (ci.next() != 1) fails++;
        if (ci.prev() != 1) fails++;
        if (ci.advance(1) != 0 || ci.value() != 2) fails++;
        if (ci.advance(-1) != 0 || ci.value() != 4) fails++;
        if (ci.advance(-5) != -1) fails++;
        while (!ci.done()) ci.next();
        if (ci.get(&v) != -1) fails++;
        if (ci.value() != 0) fails++;
        if (cr.done()) fails++;
        if (!cr.at_begin()) fails++;
        if (cr.size() != 6u) fails++;
        if (cr.position() != 0u) fails++;
        if (cr.remaining() != 6u) fails++;
        if (cr.category() != (int)STDLIB_ITER_RANDOM_ACCESS) fails++;
        if (cr.address() != ca + 5) fails++;
        if (cr.value() != 4) fails++;
        if (cr.get(&v) != 0 || v != 4) fails++;
        if (cr.next() != 1) fails++;
        if (cr.prev() != 1) fails++;
        if (cr.advance(2) != 0 || cr.value() != 8) fails++;
        if (cr.advance(-2) != 0 || cr.value() != 4) fails++;
        if (cr.advance(9) != -1) fails++;
        while (!cr.done()) cr.next();
        if (cr.get(&v) != -1) fails++;
        if (cr.address() != (const int *)0) fails++;
        if (cr.value() != 0) fails++;
        printf("CATEGORY %s %s\n", stdlib_iter_category_name(STDLIB_ITER_INPUT),
               stdlib_iter_category_name(STDLIB_ITER_RANDOM_ACCESS));
    }

    /* ---- ordering: sort / stable_sort / partial_sort --------------------- */
    alg_sort<int>(a, a + 6);
    print_range("SORT", a, a + 6);

    alg_sort<double>(reals, reals + 4);
    printf("SORTD %.1f %.1f\n", reals[0], reals[3]);

    if (alg_stable_sort<int>(a, a + 6) != STDLIB_OK) fails++;
    print_range("STABLE", a, a + 6);
    if (alg_stable_sort<int>(a, a) != STDLIB_OK) fails++;

    {
        int p[8] = {9, 1, 8, 2, 7, 3, 6, 4};
        alg_partial_sort<int>(p, p + 3, p + 8);
        printf("PARTIAL %d %d %d\n", p[0], p[1], p[2]);
    }

    /* ---- heap operations -------------------------------------------------- */
    {
        int h[6] = {4, 2, 2, 8, 6, 4};
        alg_make_heap<int>(h, h + 6);
        if (!alg_is_heap<int>(h, h + 6)) fails++;
        printf("HEAP %d\n", h[0]);
        alg_pop_heap<int>(h, h + 6);
        printf("POPHEAP %d\n", h[5]);
        alg_push_heap<int>(h, h + 5);
        if (!alg_is_heap<int>(h, h + 5)) fails++;
        alg_sort_heap<int>(h, h + 5);
        printf("SORTHEAP %d %d\n", h[0], h[4]);
        if (!alg_is_heap<int>(a, a)) fails++;
    }

    /* ---- search ----------------------------------------------------------- */
    printf("FIND %d %d\n", alg_find<int>(a, a + 6, 4) == a + 2 ? 2 : -1,
           alg_find<int>(a, a + 6, 5) == a + 6 ? 6 : -1);
    printf("FINDIF %d %d\n", alg_find_if<int>(a, a + 6, is_even) == a ? 0 : -1,
           alg_find_if<int>(a, a + 6, is_negative) == a + 6 ? 6 : -1);
    printf("COUNT %ld %ld\n", (long)alg_count<int>(a, a + 6, 4),
           (long)alg_count<int>(a, a + 6, 5));
    printf("COUNTIF %ld %ld\n", (long)alg_count_if<int>(a, a + 6, is_even),
           (long)alg_count_if<int>(a, a + 6, is_negative));
    printf("BS %d %d %d\n", alg_binary_search<int>(a, a + 6, 4),
           alg_binary_search<int>(a, a + 6, 5),
           alg_binary_search<int>(a, a + 6, 8));
    printf("BOUNDS %d %d %d %d\n",
           alg_lower_bound<int>(a, a + 6, 4) == a + 2 ? 2 : -1,
           alg_upper_bound<int>(a, a + 6, 4) == a + 4 ? 4 : -1,
           alg_lower_bound<int>(a, a + 6, 5) == a + 4 ? 4 : -1,
           alg_upper_bound<int>(a, a + 6, 5) == a + 4 ? 4 : -1);
    printf("BOUNDS_EDGE %d %d\n",
           alg_lower_bound<int>(a, a + 6, 0) == a ? 0 : -1,
           alg_upper_bound<int>(a, a + 6, 99) == a + 6 ? 6 : -1);

    /* ---- predicates -------------------------------------------------------- */
    printf("PRED %d %d %d\n", alg_all_of<int>(a, a + 6, is_even),
           alg_any_of<int>(a, a + 6, is_even),
           alg_none_of<int>(a, a + 6, is_negative));
    printf("PRED2 %d %d\n", alg_all_of<int>(a, a + 6, is_negative),
           alg_none_of<int>(a, a + 6, is_even));

    /* ---- copy / move / transform ------------------------------------------ */
    e = alg_copy<int>(a, a + 6, b);
    printf("COPY %d %d %d\n", e == b + 6 ? 6 : -1, b[0], b[5]);
    if (!alg_equal<int>(a, a + 6, b, b + 6)) fails++;
    if (alg_equal<int>(a, a + 6, b, b + 5)) fails++;
    printf("MISMATCH %d %d\n",
           alg_mismatch<int>(a, a + 6, b, b + 6) == a + 6 ? 6 : -1,
           alg_mismatch<int>(a, a + 6, b + 2, b + 5) == a ? 0 : -1);
    e = alg_move<int>(b, b + 3, b + 1);
    printf("MOVE %d %d %d %d\n", e == b + 4 ? 4 : -1, b[0], b[1], b[2]);
    e = alg_transform<int>(a, a + 6, out, twice);
    printf("TRANSFORM %d %d %d\n", e == out + 6 ? 6 : -1, out[0], out[5]);

    /* ---- replace / remove ------------------------------------------------- */
    e = alg_copy<int>(a, a + 6, b);
    alg_replace<int>(b, b + 6, 4, 7);
    printf("REPLACE %d %d\n", b[0], b[5]);
    alg_replace_if<int>(b, b + 6, is_even, 0);
    printf("REPLACEIF %d %d %d\n", b[0], b[1], b[5]);
    e = alg_remove<int>(a, a + 6, 4);
    printf("REMOVE %d %d %d %d\n", e == a + 4 ? 4 : -1, a[0], a[1], a[2]);
    e = alg_remove_if<int>(b, b + 6, is_even);
    printf("REMOVEIF %d\n", e == b + 2 ? 2 : -1);

    /* ---- reverse / rotate / unique ---------------------------------------- */
    e = alg_copy<int>(a, a + 6, b);
    alg_reverse<int>(b, b + 6);
    print_range("REVERSE", b, b + 6);
    e = alg_rotate<int>(b, b + 2, b + 6);
    printf("ROTATE %d", e == b + 4 ? 4 : -1);
    print_range("", b, b + 6);
    e = alg_unique<int>(a, a + 6);
    printf("UNIQUE %d", e == a + 5 ? 5 : -1);
    print_range("", a, e);

    /* ---- min / max / numeric ---------------------------------------------- */
    printf("MINMAX %d %d %d %d\n", alg_min<int>(3, 7), alg_max<int>(3, 7),
           alg_min_element<int>(a, a + 3) == a ? 0 : -1,
           alg_max_element<int>(a, a + 3) == a + 2 ? 2 : -1);
    printf("ACCUM %d %d\n", alg_accumulate<int>(a, a + 3, 0),
           alg_accumulate<int>(a, a + 3, 100));
    printf("INNER %d %d\n", alg_inner_product<int>(a, a + 3, b, b + 3, 0),
           alg_inner_product<int>(a, a + 3, b, b + 2, 5));
    e = alg_adjacent_difference<int>(c, c + 4, out);
    printf("ADJDIFF %d %d %d %d\n", e == out + 4 ? 4 : -1, out[0], out[1], out[3]);
    {
        size_t visited = alg_for_each<int>(out, out + 4, add_ten);
        printf("FOREACH %ld %d\n", (long)visited, out[0]);
    }
    alg_swap<int>(&a[0], &a[1]);

    /* ---- set operations --------------------------------------------------- */
    e = alg_set_union<int>(c, c + 6, d, d + 6, out);
    printf("UNION %d", e == out + 9 ? 9 : -1);
    print_range("", out, e);
    e = alg_set_intersection<int>(c, c + 6, d, d + 6, out);
    printf("INTERSECTION %d", e == out + 3 ? 3 : -1);
    print_range("", out, e);
    e = alg_set_difference<int>(c, c + 6, d, d + 6, out);
    printf("DIFFERENCE %d", e == out + 3 ? 3 : -1);
    print_range("", out, e);
    e = alg_set_symmetric_difference<int>(c, c + 6, d, d + 6, out);
    printf("SYMMETRIC %d", e == out + 6 ? 6 : -1);
    print_range("", out, e);
    printf("INCLUDES %d %d\n", alg_includes<int>(c, c + 6, d, d + 3),
           alg_includes<int>(c, c + 6, d, d + 6));

    for (i = 0; i < 6; i++) printf("%d", c[i]);
    printf(" %s\n", fails == 0 ? "ITER_ALGO_OK" : "ITER_ALGO_FAIL");
    return fails == 0 ? 0 : 1;
}
