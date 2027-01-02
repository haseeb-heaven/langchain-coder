/* Issue #1093: the release names an alias of the managed pointer, so the
 * liveness guard must still arm on the original name. */
#include <stdio.h>
#include "cplus/cplus.h"

static volatile int g_rel = 1;

int main(void) {
    int *p = (int *)cplus_alloc(sizeof(int));
    if (p == NULL) {
        return 1;
    }
    *p = 42;
    int *q = p;
    if (g_rel) {
        cplus_release(q);
    }
    printf("alias_read=%d\n", *p);
    return 0;
}
