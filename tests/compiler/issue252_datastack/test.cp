/* Issue #252 slice: compiler-managed data-stack behaviour.
 * Verifies one-store scope reclamation and stable handles across growth.
 */
#include "cplus/cplus.h"
#include "stdlib/cplus_stack.hp"

struct item252 { int id; };

int main(void) {
    error e = error();
    goose_stack *ds = goose_stack_current(&e);
    goose_pool pool;
    goose_ref ref;
    struct item252 *it;
    unsigned char *p;
    size_t before, after;
    int fails = 0;
    int i;

    stdlib_set_error_callback((stdlib_error_callback)0);
    if (ds == (goose_stack *)0) return 1;

    /* Scope reclamation: a single top restore must undo all bump allocations. */
    {
        goose_scope frame = goose_scope(ds);
        before = (size_t)(ds->top - ds->base);
        p = (unsigned char *)goose_alloc(ds, 64u, &e);
        if (p == (unsigned char *)0) fails++;
        if ((size_t)(ds->top - ds->base) <= before) fails++;
        frame.drop();
        after = (size_t)(ds->top - ds->base);
        if (after != before) fails++;
    }

    /* Stable handles: pool growth must not move a live referenced object. */
    if (goose_pool_open(&pool, sizeof(struct item252), 2u, &e) != 0) fails++;
    if (goose_pool_take(&pool, &ref, &e) != 0) fails++;
    it = (struct item252 *)goose_ref_get(&ref, &e);
    if (it == (struct item252 *)0) fails++;
    else it->id = 252;

    /* Force the scratch stack and pool to grow while ref is still live. */
    (void)goose_alloc(ds, 256u, &e);
    for (i = 0; i < 16; ++i) {
        goose_ref other;
        if (goose_pool_take(&pool, &other, &e) == 0)
            goose_ref_release(&other, &e);
    }
    it = (struct item252 *)goose_ref_get(&ref, &e);
    if (it == (struct item252 *)0 || it->id != 252) fails++;
    goose_ref_release(&ref, &e);

    print("ISSUE252", fails);
    return fails ? 1 : 0;
}
