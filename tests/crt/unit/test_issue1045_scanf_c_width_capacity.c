/* Regression for issue #1045: the Annex K capacity must clamp an explicit
 * field width on %c/%C just as it does for %s/%[, because %c stores no
 * terminator.  Without the clamp a "%5c" conversion into a 2-byte destination
 * wrote five bytes and overwrote the adjacent field. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "safe_format.h"
#include "safe_runtime.h"

/* Annex K capacities intentionally follow %c pointers, which the host's
 * scanf format attribute does not describe. */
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
    int x = 0;
    int r = 0;

    cplus_runtime_set_violation_trap(0);

    /* Oversized width: clamped to the supplied capacity, guard untouched. */
    memset(&box, 0, sizeof box);
    memset(box.guard, 'G', sizeof box.guard);
    errno = 0;
    r = cplus_sscanf_s("ABCDE 7", "%5c %d", box.b, (size_t)2, &x);
    assert(r == 1);
    assert(box.b[0] == 'A' && box.b[1] == 'B');
    assert(x == 0 && errno == 0);
    assert(box.guard[0] == 'G' && box.guard[1] == 'G' && box.guard[2] == 'G');

    /* A width that fits the capacity is preserved verbatim. */
    memset(&box, 0, sizeof box);
    memset(box.guard, 'G', sizeof box.guard);
    x = 0;
    errno = 0;
    r = cplus_sscanf_s("CD 7", "%2c %d", box.b, (size_t)2, &x);
    assert(r == 2);
    assert(box.b[0] == 'C' && box.b[1] == 'D');
    assert(x == 7 && errno == 0);
    assert(box.guard[0] == 'G' && box.guard[1] == 'G' && box.guard[2] == 'G');

    cplus_runtime_set_violation_trap(1);
    puts("issue1045_scanf_c_width_capacity: ok");
    return 0;
}
