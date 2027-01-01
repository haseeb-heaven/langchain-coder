/* Negative control for u7_pool_slot: a pool slot still owned by the caller
 * (and a slot recycled and handed out again) must read normally. */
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
    *a = 42;
    int first = *a;
    int r = cplus_stl_release(pool, (void *)a, sizeof(int), &e);
    int *b = (int *)cplus_stl_alloc(pool, sizeof(int), _Alignof(int), &e);
    if (b == NULL) {
        return 2;
    }
    *b = 7;
    printf("first=%d released=%d second=%d\n", first, r, *b);
    return 0;
}
