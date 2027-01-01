/* A read of a freed object reached through a global table and a getter.
 * The pointer is stored in the table, released, and read back through the
 * small helper: the static checker must reject it and the runtime guard must
 * trap instead of printing the stale value. */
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
    cplus_release(p);
    int *q = lookup(0);
    printf("%d\n", *q);
    return 0;
}
