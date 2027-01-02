/* Issue #1096: releasing the same pool slot twice must be refused instead
 * of self-linking the free list and handing out one address twice. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/stl_policies.hp"

int main(void) {
    Error e = Error();
    int *a = (int *)cplus_stl_alloc(pool, sizeof(int), _Alignof(int), &e);
    if (a == NULL) {
        return 1;
    }
    *a = 10;
    cplus_stl_release(pool, (void *)a, sizeof(int), &e);
    cplus_stl_release(pool, (void *)a, sizeof(int), &e);
    int *b = (int *)cplus_stl_alloc(pool, sizeof(int), _Alignof(int), &e);
    int *c = (int *)cplus_stl_alloc(pool, sizeof(int), _Alignof(int), &e);
    printf("b==c:%d\n", b == c ? 1 : 0);
    return 0;
}
