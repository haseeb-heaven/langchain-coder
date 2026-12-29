/* Issue #873 regression: resolving a valid slot handle must work for every
 * index, not just slot 0 (whose address happens to be the pool base).  Also
 * covers the facades stdlib_pool_ref_get and goose_ref_get, which share the
 * same implementation.
 *
 * Prints "SLOT_REF_INTERIOR <checks> <failures>"; exits non-zero on failure. */
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/mempool.hp"
#include "stdlib/scoped_mem.hp"
#include "stdlib/cplus_stack.hp"

struct slot_item { int id; int hp; };

static int checks = 0;
static int failures = 0;

static void check(int cond) {
    checks++;
    if (!cond) failures++;
}

int main(void) {
    error e = error();
    stdlib_slot_pool sp;
    stdlib_slot_ref refs[6];
    {
        int i;
        check(stdlib_slot_pool_init(&sp, 16u, 2u, &e) == STDLIB_OK);
        /* Initial capacity 2 forces growth on the third handle; every handle
         * must resolve both before and after the backing array moves. */
        for (i = 0; i < 6; i++)
            check(stdlib_slot_pool_alloc_ref(&sp, &refs[i], &e) == STDLIB_OK);
        for (i = 0; i < 6; i++) {
            unsigned char *p = (unsigned char *)stdlib_slot_ref_get(&refs[i], &e);
            check(p != (unsigned char *)0);
            check(p == sp.items + (size_t)i * sp.slot_size);
            if (p != (unsigned char *)0) p[0] = (unsigned char)(i + 1);
        }
        for (i = 0; i < 6; i++) {
            unsigned char *p = (unsigned char *)stdlib_slot_ref_get(&refs[i], &e);
            check(p != (unsigned char *)0 && p[0] == (unsigned char)(i + 1));
        }
        /* A freed slot is refused when read through its stale handle, and a
         * reused slot resolves again through its new handle. */
        stdlib_slot_ref stale = refs[1];
        stdlib_slot_ref reused;
        stdlib_slot_ref_free(&refs[1], &e);
        check(stdlib_slot_ref_get(&stale, &e) == (void *)0);
        check(e.code() == CPLUS_EXIT_USE_AFTER_FREE);
        check(stdlib_slot_pool_alloc_ref(&sp, &reused, &e) == STDLIB_OK);
        check(reused.index == 1);
        check(stdlib_slot_ref_get(&reused, &e) == (void *)(sp.items + sp.slot_size));
        for (i = 0; i < 6; i++)
            if (i != 1) stdlib_slot_ref_free(&refs[i], &e);
        stdlib_slot_pool_destroy(&sp, &e);
    }
    {
        stdlib_handle_pool hp;
        stdlib_pool_ref r1, r2;
        struct slot_item *a, *b;
        check(stdlib_handle_pool_open(&hp, sizeof(struct slot_item), 4u, &e) == STDLIB_OK);
        check(stdlib_handle_pool_take(&hp, &r1, &e) == STDLIB_OK);
        check(stdlib_handle_pool_take(&hp, &r2, &e) == STDLIB_OK);
        a = (struct slot_item *)stdlib_pool_ref_get(&r1, &e);
        check(a != (struct slot_item *)0);
        b = (struct slot_item *)stdlib_pool_ref_get(&r2, &e);
        check(b != (struct slot_item *)0);
        check(a != b);
        if (a != (struct slot_item *)0) { a->id = 11; a->hp = 12; }
        if (b != (struct slot_item *)0) { b->id = 21; b->hp = 22; }
        a = (struct slot_item *)stdlib_pool_ref_get(&r1, &e);
        b = (struct slot_item *)stdlib_pool_ref_get(&r2, &e);
        check(a != (struct slot_item *)0 && a->id == 11 && a->hp == 12);
        check(b != (struct slot_item *)0 && b->id == 21 && b->hp == 22);
        stdlib_pool_ref_release(&r1, &e);
        stdlib_pool_ref_release(&r2, &e);
        stdlib_slot_pool_destroy(&hp, &e);
    }
    {
        goose_pool gp;
        goose_ref r1, r2;
        struct slot_item *a, *b;
        check(goose_pool_open(&gp, sizeof(struct slot_item), 4u, &e) == STDLIB_OK);
        check(goose_pool_take(&gp, &r1, &e) == STDLIB_OK);
        check(goose_pool_take(&gp, &r2, &e) == STDLIB_OK);
        a = (struct slot_item *)goose_ref_get(&r1, &e);
        check(a != (struct slot_item *)0);
        b = (struct slot_item *)goose_ref_get(&r2, &e);
        check(b != (struct slot_item *)0);
        check(a != b);
        if (a != (struct slot_item *)0) { a->id = 31; a->hp = 32; }
        if (b != (struct slot_item *)0) { b->id = 41; b->hp = 42; }
        a = (struct slot_item *)goose_ref_get(&r1, &e);
        b = (struct slot_item *)goose_ref_get(&r2, &e);
        check(a != (struct slot_item *)0 && a->id == 31 && a->hp == 32);
        check(b != (struct slot_item *)0 && b->id == 41 && b->hp == 42);
        goose_ref_release(&r1, &e);
        goose_ref_release(&r2, &e);
        stdlib_slot_pool_destroy(&gp, &e);
    }
    println("SLOT_REF_INTERIOR", checks, failures);
    return failures == 0 ? 0 : 1;
}
