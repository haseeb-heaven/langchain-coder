/* Regression for issue #1073: the Annex K rsize_t capacity that follows a
 * bounded conversion must be consumed for the LAST conversion too.  Before
 * the fix a trailing %5c wrote five bytes into a two-byte destination and a
 * trailing %s (even the canonical sscanf_s("abc", "%s", w, sizeof w)) was
 * refused as unbounded.  Also covers the 16-conversion table bound, which
 * refused a format with exactly CPLUS_SCAN_MAX_ARGS conversions. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "safe_format.h"
#include "safe_runtime.h"

/* Annex K capacities intentionally follow %c/%s/%[ pointers, which the
 * host's scanf format attribute does not describe. */
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wformat"
#elif defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wformat"
#endif

int main(void) {
    struct {
        char b[2];
        char guard[3];
    } box;
    char word[8];
    char scanset[4];
    int vals[16];
    int refused[17];
    int x = 0;
    int r = 0;
    int i;

    cplus_runtime_set_violation_trap(0);

    /* Trailing %5c with capacity 2: the width is clamped and the guard
     * bytes behind the destination are untouched. */
    memset(&box, 0, sizeof box);
    memset(box.guard, 'G', sizeof box.guard);
    errno = 0;
    r = sscanf_s("ABCDE", "%5c", box.b, (size_t)2);
    assert(r == 1);
    assert(box.b[0] == 'A' && box.b[1] == 'B');
    assert(box.guard[0] == 'G' && box.guard[1] == 'G' && box.guard[2] == 'G');

    /* Canonical single-conversion Annex K %s: the capacity is the bound. */
    memset(word, 0, sizeof word);
    r = sscanf_s("abc", "%s", word, (size_t)sizeof word);
    assert(r == 1);
    assert(strcmp(word, "abc") == 0);

    /* Trailing %s after a non-bounded conversion. */
    memset(word, 0, sizeof word);
    x = 0;
    r = sscanf_s("42 abc", "%d %s", &x, word, (size_t)sizeof word);
    assert(r == 2);
    assert(x == 42 && strcmp(word, "abc") == 0);

    /* Trailing scanset with capacity. */
    memset(scanset, 0, sizeof scanset);
    r = sscanf_s("abc", "%[a-z]", scanset, (size_t)sizeof scanset);
    assert(r == 1);
    assert(strcmp(scanset, "abc") == 0);

    /* Exactly CPLUS_SCAN_MAX_ARGS (16) conversions are accepted. */
    for (i = 0; i < 16; ++i) vals[i] = -1;
    r = sscanf_s("0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15",
                       "%d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d",
                       &vals[0], &vals[1], &vals[2], &vals[3],
                       &vals[4], &vals[5], &vals[6], &vals[7],
                       &vals[8], &vals[9], &vals[10], &vals[11],
                       &vals[12], &vals[13], &vals[14], &vals[15]);
    assert(r == 16);
    for (i = 0; i < 16; ++i) assert(vals[i] == i);

    /* 17 conversions are still refused. */
    errno = 0;
    r = sscanf_s("0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16",
                       "%d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d",
                       &refused[0], &refused[1], &refused[2], &refused[3],
                       &refused[4], &refused[5], &refused[6], &refused[7],
                       &refused[8], &refused[9], &refused[10], &refused[11],
                       &refused[12], &refused[13], &refused[14], &refused[15],
                       &refused[16]);
    assert(r == -1);

    cplus_runtime_set_violation_trap(1);
    puts("issue1073_scanf_trailing_capacity: ok");
    return 0;
}
