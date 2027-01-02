/* Issue #1094 A: dereference of a getter call result is behind a call
 * boundary, so the liveness guard must wrap the whole call expression. */
#include <stdio.h>
#include "cplus/cplus.h"

static int *g_table[4];
static volatile int g_rel = 1;

static int *lookup(int i) {
    return g_table[i];
}

int main(void) {
    int *p = (int *)cplus_alloc(sizeof(int));
    if (p == NULL) {
        return 1;
    }
    *p = 77;
    g_table[0] = p;
    if (g_rel) {
        cplus_release(p);
    }
    printf("call_read=%d\n", *lookup(0));
    return 0;
}
