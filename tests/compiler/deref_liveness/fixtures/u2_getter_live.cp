/* Negative control for u2_getter_read: the same table + getter read with the
 * allocation still live must pass the static check and print 42. */
#include <stdio.h>
#include "cplus/cplus.h"

static int *g_table[4];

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
    int *q = lookup(0);
    printf("%d\n", *q);
    cplus_release(p);
    return 0;
}
