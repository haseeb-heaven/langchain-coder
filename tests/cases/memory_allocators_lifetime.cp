/* C+ memory API: raw-storage lifetime and explicit construction/destruction. */
#include <stdio.h>
#include "stdlib/datastack.hp"
#include "stdlib/mempool.hp"
#include "stdlib/arena.hp"

static int ticks = 0;
static int drops = 0;

class Tick {
    int value;
public:
    Tick() { this->value = 77; ticks = ticks + 1; }
    int get(void) { return this->value; }
    void drop(void) { drops = drops + 1; }
};

static int checks = 0;
static int failures = 0;
static void ck(int cond, const char *name) {
    checks++;
    if (!cond) { failures++; printf("FAIL %s\n", name); }
}

int main(void) {
    /* Allocation is raw storage: no constructor runs, bytes are zeroed. */
    {
        datastack<Tick> ds;
        Tick* t = ds.allocate();
        ck(t != (Tick*)0, "datastack tick alloc");
        ck(ticks == 0, "datastack ctor not called");
        ck(t->get() == 0, "datastack raw zeroed");
        ck(ds.deallocate(t) == 0, "datastack dealloc");
        ck(drops == 0, "datastack drop not called");
    }
    {
        pool<Tick> pl;
        Tick* t = pl.allocate();
        ck(t != (Tick*)0, "pool tick alloc");
        ck(ticks == 0, "pool ctor not called");
        ck(t->get() == 0, "pool raw zeroed");
        ck(pl.deallocate(t) == 0, "pool dealloc");
        ck(drops == 0, "pool drop not called");
    }
    {
        arena ar;
        Tick* t = (Tick*)ar.allocate(sizeof(Tick));
        ck(t != (Tick*)0, "arena tick alloc");
        ck(ticks == 0, "arena ctor not called");
        ck(t->get() == 0, "arena raw zeroed");
        ar.reset();
        ck(drops == 0, "arena reset drop not called");
    }

    /* Caller-owned lifetime: explicit construction/destruction is manual. */
    {
        Tick* t = (Tick*)0;
        arena manual;
        t = (Tick*)manual.allocate(sizeof(Tick));
        ck(t != (Tick*)0, "manual alloc");
        /* Placement construction is not part of this allocator API; the
         * caller initialises the storage and calls drop() before reset(). */
        *t = Tick();
        ck(ticks == 1 && t->get() == 77, "manual construction");
        t->drop();
        ck(drops == 1, "manual destruction");
        manual.reset();
    }

    printf("MEMORY_LIFETIME checks=%d failures=%d ticks=%d drops=%d\n",
           checks, failures, ticks, drops);
    return failures == 0 ? 0 : 1;
}
