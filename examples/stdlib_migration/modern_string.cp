/* Issue #250 stdlib migration: Goose-style modern C+ string APIs.
 *
 * Demonstrates the allocator-aware, RAII string vocabulary from
 * stdlib/ctl/string.hp (policy-backed owned string) on the calling thread's
 * DataStack policy, with one-store scope release.
 *
 * No raw heap in the hot loop: every string byte comes from the DataStack
 * policy.  The test builds with -DCPLUS_NO_HEAP, so a direct
 * malloc/cplus_alloc/stdlib_alloc in this source would not compile.
 *
 * Output is one deterministic line with an FNV-1a checksum of all string
 * bytes, so an external runner can verify that the work actually ran.
 */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/ctl/string.hp"
#include "stdlib/no_heap.hp"  /* policy macros AFTER the headers */

#define MODERN_STRING_ROUNDS 128
#define MODERN_STRING_PARTS 8

int main(void) {
    unsigned long long checksum = 1469598103934665603ULL;
    int failures = 0;
    int round;

    for (round = 0; round < MODERN_STRING_ROUNDS; ++round) {
        string<data_stack> line = "frame";
        char part[24];
        int i;

        for (i = 0; i < MODERN_STRING_PARTS; ++i) {
            snprintf(part, sizeof(part), "|%d:%04x", round,
                     (round * 37 + i) & 0xFFFF);
            if (line.append(part) != 0) {
                ++failures;
                break;
            }
        }

        if (line.len() != line.length() || line.length() == 0u ||
            line.find("|") != 5) {
            ++failures;
        } else {
            const char *bytes = line.c_str();
            size_t n = line.length();
            size_t k;
            for (k = 0; k < n; ++k) {
                checksum ^= (unsigned long long)(unsigned char)bytes[k];
                checksum *= 1099511628211ULL;
            }
        }

        line.drop();
        if (line.size() != 0u)
            ++failures;
    }

    printf("MODERN_STRING rounds=%d checksum=%llu failures=%d\n",
           MODERN_STRING_ROUNDS, checksum, failures);
    return failures == 0 ? 0 : 1;
}
