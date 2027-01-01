/* Runtime half of the u2 miss: the release sits behind a value the static
 * checker cannot fold, so the build only warns (--no-werror compiles it) and
 * the freed read must trap at run time through the same table + getter path. */
#include <stdio.h>
#include "cplus/cplus.h"

static int *g_table[4];
static volatile int g_release = 1;

static int *lookup(int i) {
    return g_table[i];
}

int main(void) {
    int *p = (int *)cplus_alloc(sizeof(int));
    if (p == NULL) {
        return 1;
    }
    *p = 42;
    g_table[0] = p;
    if (g_release) {
        cplus_release(p);
    }
    int *q = lookup(0);
    printf("%d\n", *q);
    return 0;
}
