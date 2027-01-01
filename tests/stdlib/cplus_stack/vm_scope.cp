/* Issue #252 evidence through the goose facade: VM-backed scratch stack,
 * nested one-store scope release, and the no-heap scratch allocator vtable. */
#include "cplus/cplus.h"
#include "stdlib/cplus_stack.hp"

int main(void) {
    error e = error();
    goose_stack *ds = goose_stack_current(&e);
    stdlib_allocator alloc;
    unsigned char *outer_first;
    unsigned char *inner_first;
    size_t outer_before, inner_before, after, gen0;
    int fails = 0;

    stdlib_set_error_callback((stdlib_error_callback)0);
    if (ds == (goose_stack *)0) return 1;
    if (ds->backing != 1) fails++;
    if (ds->capacity < (size_t)STDLIB_DATASTACK_RESERVE) fails++;

    alloc = goose_allocator();
    if (alloc.alloc == (void *)0 || alloc.realloc == (void *)0 ||
        alloc.release == (void *)0 || alloc.reset == (void *)0) fails++;
    gen0 = ds->generation;
    outer_before = (size_t)(ds->top - ds->base);
    {
        goose_scope outer = goose_scope(ds);
        outer_first = (unsigned char *)goose_alloc(ds, 32u, &e);
        if (outer_first == (unsigned char *)0) fails++;
        {
            goose_scope inner = goose_scope(ds);
            inner_before = (size_t)(ds->top - ds->base);
            inner_first = (unsigned char *)alloc.alloc(alloc.ctx, 48u, 16u);
            if (inner_first == (unsigned char *)0) fails++;
            if (goose_alloc(ds, 64u, &e) == (void *)0) fails++;
            inner.drop();
            after = (size_t)(ds->top - ds->base);
            if (after != inner_before) fails++;
        }
        after = (size_t)(ds->top - ds->base);
        if (after != inner_before) fails++;   /* inner release left outer intact */
        outer.drop();
        after = (size_t)(ds->top - ds->base);
        if (after != outer_before) fails++;
        if (ds->generation != gen0) fails++;
    }
    if (goose_alloc(ds, 32u, &e) != (void *)outer_first) fails++;
    print("VM_SCOPE", fails);
    return fails ? 1 : 0;
}
