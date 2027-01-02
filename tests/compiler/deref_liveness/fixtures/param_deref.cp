/* Issue #1094 B: the dereference happens inside a callee that receives the
 * managed pointer, so the callee parameter must be guarded too. */
#include <stdio.h>
#include "cplus/cplus.h"

static volatile int g_rel = 1;

static int read_it(int *p) {
    return *p;
}

int main(void) {
    int *p = (int *)cplus_alloc(sizeof(int));
    if (p == NULL) {
        return 1;
    }
    *p = 55;
    if (g_rel) {
        cplus_release(p);
    }
    printf("param_read=%d\n", read_it(p));
    return 0;
}
