/* Negative control for param_deref: the pointer passed to the callee is
 * still live. */
#include <stdio.h>
#include "cplus/cplus.h"

static int read_it(int *p) {
    return *p;
}

int main(void) {
    int *p = (int *)cplus_alloc(sizeof(int));
    if (p == NULL) {
        return 1;
    }
    *p = 55;
    int v = read_it(p);
    printf("param_live=%d\n", v);
    cplus_release(p);
    return 0;
}
