#include <stdio.h>
#include <stdint.h>

typedef struct { uint64_t a, b; } Pair;

int main(int argc, char **argv) {
    (void)argv;
    uint64_t n = 8000000000ULL + (uint64_t)(argc - 1);
    Pair p = { 0x123456789abcdef0ULL, 0x0fedcba987654321ULL };
    uint64_t sum = 0;
    for (uint64_t i = 0; i < n; i++) {
        p.a = p.a * 6364136223846793005ULL + i;
        p.b ^= (p.a >> 29) + (p.b << 7) + i;
        sum += (p.a ^ p.b);
    }
    printf("%llu\n", (unsigned long long)sum);
    return 0;
}
