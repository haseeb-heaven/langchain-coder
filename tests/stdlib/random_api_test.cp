/* Random (stdlib/random.hp): deterministic xoshiro256** generator.
 *
 * Every public entry of stdlib/random.hp is called here, so the native coverage
 * tool sees a real call site.  Goldens pin the exact sequence for seed 42 and
 * seed 0.  Exits non-zero if any documented behaviour is violated.
 */
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/random.hp"

static int checks = 0;
static int failures = 0;

static void check(int condition, const char *label) {
    checks++;
    if (!condition) {
        failures++;
        printf("FAIL %s\n", label);
    }
}

static void test_random(void) {
    error err = error();

    Random gen_a = Random(42ULL);
    Random gen_b = Random(42ULL);
    unsigned long long first_a = gen_a.next_u64();
    unsigned long long first_b = gen_b.next_u64();
    check(first_a == first_b, "random same seed same output");
    check(first_a == 1546998764402558742ULL, "random golden first output");
    unsigned long long second_a = gen_a.next_u64();
    check(second_a == 6990951692964543102ULL, "random golden second output");

    Random gen_c = Random(43ULL);
    check(gen_c.next_u64() != first_a, "random different seed differs");
    Random zero_seed = Random(0ULL);
    check(zero_seed.next_u64() == 11091344671253066420ULL,
          "random zero seed golden");

    Random reseeded = Random(1ULL);
    unsigned long long ignored = reseeded.next_u64();
    reseeded.seed(42ULL);
    check(reseeded.next_u64() == first_a && ignored != first_a,
          "random seed resets sequence");

    Random copied = gen_a;
    unsigned long long from_copy = copied.next_u64();
    unsigned long long from_original = gen_a.next_u64();
    check(from_copy == from_original, "random copy carries independent state");

    check(gen_b.next_bounded(0ULL) == 0ULL &&
              gen_b.next_bounded(1ULL) == 0ULL,
          "random bounded trivial");
    int bounded_ok = 1;
    int index;
    for (index = 0; index < 64; index++) {
        unsigned long long bounded = gen_b.next_bounded(10ULL);
        if (bounded >= 10ULL)
            bounded_ok = 0;
    }
    check(bounded_ok == 1, "random bounded stays under count");

    int integer_ok = 1;
    int saw_low = 0;
    int saw_high = 0;
    for (index = 0; index < 200; index++) {
        long long die = gen_a.integer(1, 6, &err);
        if (err.ok() != 1 || die < 1 || die > 6)
            integer_ok = 0;
        if (die == 1)
            saw_low = 1;
        if (die == 6)
            saw_high = 1;
    }
    check(integer_ok == 1 && saw_low == 1 && saw_high == 1,
          "random integer inclusive range");

    long long single = gen_a.integer(7, 7, &err);
    check(single == 7 && err.ok() == 1, "random integer degenerate range");
    long long negative = gen_a.integer(-10, -5, &err);
    check(negative >= -10 && negative <= -5 && err.ok() == 1,
          "random integer negative range");
    long long whole_range = gen_a.integer(LLONG_MIN, LLONG_MAX, &err);
    check(err.ok() == 1 && whole_range >= LLONG_MIN &&
              whole_range <= LLONG_MAX,
          "random integer full range");
    long long bad_range = gen_a.integer(5, 1, &err);
    check(bad_range == 0 && err.failed_now() == 1 &&
              err.category() == STDLIB_CATEGORY_RANGE,
          "random integer inverted range fails");

    int real_ok = 1;
    for (index = 0; index < 100; index++) {
        double sample = gen_a.real(2.5, 7.5, &err);
        if (err.ok() != 1 || sample < 2.5 || sample >= 7.5)
            real_ok = 0;
    }
    check(real_ok == 1, "random real half-open range");
    double constant_real = gen_a.real(5.0, 5.0, &err);
    check(constant_real == 5.0 && err.ok() == 1,
          "random real degenerate range");
    double bad_real = gen_a.real(1.0, 0.0, &err);
    check(bad_real == 0.0 && err.failed_now() == 1 &&
              err.category() == STDLIB_CATEGORY_RANGE,
          "random real inverted range fails");

    int deck[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    int deck_copy[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    int present[11];
    int shuffle_index;
    for (shuffle_index = 0; shuffle_index <= 10; shuffle_index++)
        present[shuffle_index] = 0;
    Random shuffle_a = Random(99ULL);
    Random shuffle_b = Random(99ULL);
    check(shuffle_a.shuffle(deck, (size_t)10, sizeof(int), &err) == STDLIB_OK &&
              err.ok() == 1,
          "random shuffle succeeds");
    check(shuffle_b.shuffle(deck_copy, (size_t)10, sizeof(int), &err) ==
              STDLIB_OK,
          "random shuffle second succeeds");
    int permutation_ok = 1;
    int deterministic_ok = 1;
    for (shuffle_index = 0; shuffle_index < 10; shuffle_index++) {
        int value = deck[shuffle_index];
        if (value < 1 || value > 10 || present[value] != 0)
            permutation_ok = 0;
        else
            present[value] = 1;
        if (deck[shuffle_index] != deck_copy[shuffle_index])
            deterministic_ok = 0;
    }
    check(permutation_ok == 1, "random shuffle is a permutation");
    check(deterministic_ok == 1, "random shuffle is reproducible");

    int single_item = 5;
    check(shuffle_a.shuffle(&single_item, (size_t)1, sizeof(int), &err) ==
              STDLIB_OK &&
              single_item == 5,
          "random shuffle single element no-op");
    check(shuffle_a.shuffle(&single_item, (size_t)2, (size_t)0, &err) ==
              STDLIB_FAIL &&
              err.category() == STDLIB_CATEGORY_INVALID,
          "random shuffle zero element size fails");
    check(shuffle_a.shuffle(NULL, (size_t)2, sizeof(int), &err) ==
              STDLIB_FAIL &&
              err.category() == STDLIB_CATEGORY_INVALID,
          "random shuffle null buffer fails");
}

int main(void) {
    test_random();
    println("random-api", checks - failures, "of", checks, "checks passed");
    if (failures != 0)
        return 1;
    return 0;
}
