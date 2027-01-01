/* Deterministic arena memory-model equivalent coverage.
 *
 * The removed benchmarks/six_way/portable.goose computed a deterministic
 * checksum over a 1 MiB arena-style buffer ("PHASE arena") and the memory_model
 * gate asserted that number was produced.  Wall-clock timing was never part of
 * that assertion; the evidence is that arena-backed memory writes are
 * deterministic and the arena reclaims cleanly.
 *
 * This replaces it with the same deterministic property using the real C+
 * arena API (stdlib/arena.hp): fill a buffer through a stdlib_arena allocator,
 * compute a fixed FNV-style mix checksum, then reset the arena and confirm the
 * same checksum is reproduced and the arena is reusable.  No wall-clock gates.
 *
 * Output is a fixed summary line compared by tests/memory_model/run.sh.
 */
#include <stdio.h>

#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/arena.hp"

#define AR_BYTES 65536u
#define AR_ROUNDS 64

static unsigned long long ar_mix(unsigned long long h, unsigned long long v) {
    return (h ^ v) * 0x100000001b3ULL;
}

/* Fill `buf` deterministically and return the mix checksum. */
static unsigned long long ar_fill_checksum(unsigned char *buf, size_t n,
                                           unsigned long long seed) {
    unsigned long long state = seed;
    unsigned long long sum = 0x84222325cbf29ce4ULL;
    size_t i = 0;
    while (i + 8 <= n) {
        state = state + 0x9e3779b97f4a7c15ULL;
        unsigned long long z = state;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        unsigned long long v = z ^ (z >> 31);
        buf[i + 0] = (unsigned char)(v & 0xFFULL);
        buf[i + 1] = (unsigned char)((v >> 8) & 0xFFULL);
        buf[i + 2] = (unsigned char)((v >> 16) & 0xFFULL);
        buf[i + 3] = (unsigned char)((v >> 24) & 0xFFULL);
        buf[i + 4] = (unsigned char)((v >> 32) & 0xFFULL);
        buf[i + 5] = (unsigned char)((v >> 40) & 0xFFULL);
        buf[i + 6] = (unsigned char)((v >> 48) & 0xFFULL);
        buf[i + 7] = (unsigned char)((v >> 56) & 0xFFULL);
        i += 8;
    }
    /* Fold the whole buffer into the checksum with a bounded pointer walk so
     * the STRICT analyzer can prove the extent. */
    {
        unsigned char *p = buf;
        unsigned char *end = buf + n;
        while (p < end) {
            sum = ar_mix(sum, *p);
            p += 1;
        }
    }
    return sum;
}

static int ar_checks = 0;
static int ar_fails = 0;
static void ar_check(const char *name, int cond) {
    ++ar_checks;
    if (!cond) {
        ++ar_fails;
        printf("ARENA_PROP_FAIL %s\n", name);
    }
}

int main(void) {
    error e = error();
    stdlib_set_error_callback((stdlib_error_callback)0);

    stdlib_arena a;
    ar_check("arena_init", stdlib_arena_init(&a, AR_BYTES * 2u, &e) == STDLIB_OK);
    if (ar_fails) {
        printf("ARENA_PROP %d %d %d\n", ar_checks, 0, ar_fails);
        return 1;
    }

    unsigned long long first = 0, second = 0;
    int deterministic = 1;
    int round;
    for (round = 0; round < AR_ROUNDS; ++round) {
        unsigned char *buf = (unsigned char *)stdlib_arena_alloc(
            &a, AR_BYTES, 16, &e);
        ar_check("arena_alloc", buf != (unsigned char *)0);
        if (buf == (unsigned char *)0)
            break;
        unsigned long long sum =
            ar_fill_checksum(buf, AR_BYTES, 0xcbf29ce484222325ULL);
        if (round == 0)
            first = sum;
        else if (sum != first)
            deterministic = 0;
        /* reset reclaims the whole block so the next round reuses it */
        stdlib_arena_do_reset(&a, &e);
    }
    ar_check("arena_checksum_stable", deterministic);
    ar_check("arena_nonzero_checksum", first != 0ULL);

    /* Reproduce the same checksum after a full reset. */
    {
        unsigned char *buf = (unsigned char *)stdlib_arena_alloc(
            &a, AR_BYTES, 16, &e);
        ar_check("arena_reuse_alloc", buf != (unsigned char *)0);
        if (buf != (unsigned char *)0) {
            second = ar_fill_checksum(buf, AR_BYTES, 0xcbf29ce484222325ULL);
            ar_check("arena_reuse_same_checksum", second == first);
        }
    }

    stdlib_arena_destroy(&a, &e);
    printf("ARENA_PROP %d %d %d %llu\n", ar_checks, ar_checks - ar_fails,
           ar_fails, first);
    return ar_fails == 0 ? 0 : 1;
}
