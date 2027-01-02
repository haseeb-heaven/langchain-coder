/* Negative control for call_deref: the getter call result is still live. */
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
    *p = 77;
    g_table[0] = p;
    int v = *lookup(0);
    printf("call_live=%d\n", v);
    cplus_release(p);
    return 0;
}
