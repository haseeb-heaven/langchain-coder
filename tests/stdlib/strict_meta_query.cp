/* Regression: allocator metadata queries are out-of-band liveness probes and
 * may be called on a released pointer under STRICT (no dereference). */
#include "cplus/cplus.h"
#include "stdlib/error.hp"

int main(void) {
    void *p = stdlib_alloc(8u);
    unsigned long long g;
    if (p == NULL)
        return 2;
    g = stdlib_alloc_generation(p);
    stdlib_release(p);
    if (stdlib_alloc_size(p) != 0u)
        return 3;
    if (stdlib_alloc_generation(p) != 0ULL)
        return 4;
    if (stdlib_alloc_check_generation(p, g) != 0)
        return 5;
    println("strict_meta_query ok");
    return 0;
}
