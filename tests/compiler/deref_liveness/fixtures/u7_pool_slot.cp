/* A policy pool slot read after cplus_stl_release: the slot is recycled
 * through the pool free list instead of being freed, so the memory stays
 * mapped and the read silently returns the free-list link unless the
 * release poisoned the slot. */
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
    int r = cplus_stl_release(pool, (void *)a, sizeof(int), &e);
    printf("released=%d value_after_release=%d\n", r, *a);
    return 0;
}
