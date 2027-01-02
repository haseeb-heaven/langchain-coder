/* Negative control for alias_release: the alias exists but nothing has been
 * released yet, so the read must print the live value. */
#include <stdio.h>
#include "cplus/cplus.h"

int main(void) {
    int *p = (int *)cplus_alloc(sizeof(int));
    if (p == NULL) {
        return 1;
    }
    *p = 42;
    int *q = p;
    int v = *p;
    printf("alias_live=%d\n", v);
    cplus_release(q);
    return 0;
}
