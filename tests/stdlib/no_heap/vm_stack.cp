/* Issue #252 evidence (no-heap policy): the thread scratch stack is a VM
 * reservation with commit-on-demand, and a scope reclaims every bump
 * allocation with one saved-top store.  Uses no raw heap call. */
#include "cplus/cplus.h"
#include "stdlib/scoped_mem.hp"
#include "stdlib/no_heap.hp"  /* policy macros AFTER all headers */

int main(void) {
    error e = error();
    stdlib_scoped_stack *ds = stdlib_scoped_stack_current(&e);
    unsigned char *first;
    size_t before, after, committed0, committed1, committed2, gen0;
    int fails = 0;
    int i;

    stdlib_set_error_callback((stdlib_error_callback)0);
    if (ds == (stdlib_scoped_stack *)0) return 1;

    /* One VM reservation per thread, not a small checked-heap buffer. */
    if (ds->backing != 1) fails++;                     /* 1 = mmap/VirtualAlloc */
    if (ds->base == (unsigned char *)0) fails++;
    if (ds->page == 0u) fails++;
    if (ds->capacity < (size_t)STDLIB_DATASTACK_RESERVE) fails++;
    committed0 = ds->committed;
    if (committed0 >= ds->capacity) fails++;

    /* Commit on demand: pages become writable only when the bump reaches them. */
    if (stdlib_scoped_alloc(ds, 64u, &e) == (void *)0) fails++;
    committed1 = ds->committed;
    if (committed1 <= committed0 || committed1 > ds->capacity) fails++;
    if (stdlib_scoped_alloc(ds, 64u * 1024u, &e) == (void *)0) fails++;
    committed2 = ds->committed;
    if (committed2 <= committed1 || committed2 > ds->capacity) fails++;

    /* One-store scope release: many bumps, one saved-top restore. */
    before = (size_t)(ds->top - ds->base);
    gen0 = ds->generation;
    {
        stdlib_scoped_scope frame = stdlib_scoped_scope(ds);
        first = (unsigned char *)stdlib_scoped_alloc(ds, 32u, &e);
        if (first == (unsigned char *)0) fails++;
        for (i = 0; i < 64; ++i) {
            if (stdlib_scoped_alloc(ds, 48u, &e) == (void *)0) fails++;
        }
        if ((size_t)(ds->top - ds->base) <= before) fails++;
        frame.drop();
        after = (size_t)(ds->top - ds->base);
        if (after != before) fails++;
        if (ds->generation != gen0) fails++;  /* no per-object bookkeeping */
    }
    /* The restored top is reused by the next bump (no hidden per-object free). */
    if (stdlib_scoped_alloc(ds, 32u, &e) != (void *)first) fails++;

    println("VM_STACK", fails);
    return fails ? 1 : 0;
}
