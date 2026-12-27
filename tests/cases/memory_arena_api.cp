/* C+ memory API: arena bump allocator with reset. */
#include <stdio.h>
#include <stdint.h>
#include "stdlib/arena.hp"

typedef struct Pair { int a; int b; } Pair;

static int checks = 0;
static int failures = 0;
static void ck(int cond, const char *name) {
    checks++;
    if (!cond) { failures++; printf("FAIL %s\n", name); }
}

int main(void) {
    /* Target syntax. */
    arena memory;
    int* first = (int*)memory.allocate(sizeof(int)); *first = 100;
    int* second = (int*)memory.allocate(sizeof(int)); *second = 200;
    ck(first != (int*)0 && second != (int*)0, "target pointers");
    ck(*first == 100 && *second == 200, "target values");
    ck(first != second, "distinct pointers");
    memory.reset();
    ck(memory.used() == 0u, "reset used zero");
    int* reused = (int*)memory.allocate(sizeof(int));
    ck(reused == first, "reset reuses storage");
    ck(*reused == 0, "reset storage zeroed");

    /* Multiple allocations and alignment. */
    {
        Pair* p = (Pair*)memory.allocate(sizeof(Pair));
        ck(p != (Pair*)0, "pair pointer type");
        if (p != (Pair*)0) { p->a = 3; p->b = 4; }
        ck(p != (Pair*)0 && p->a == 3 && p->b == 4, "pair read write");
        ck(((uintptr_t)p & 15u) == 0u, "default alignment 16");
        void* aligned = memory.allocate_aligned(sizeof(int), 64u);
        ck(aligned != (void*)0 && ((uintptr_t)aligned & 63u) == 0u, "explicit alignment 64");
        ck(memory.used() > 0u, "used grows");
        memory.reset();
        ck(memory.used() == 0u, "second reset");
    }

    /* Capacity exhaustion fails closed; reset makes the arena reusable. */
    {
        arena small;
        ck(small.init(128u) == 0, "sized init");
        ck(small.capacity() == 128u, "sized capacity");
        void* a = small.allocate(64u);
        ck(a != (void*)0, "sized alloc");
        ck(small.allocate(128u) == (void*)0, "exhaustion returns null");
        ck(small.allocate(0u) == (void*)0, "zero size rejected");
        small.reset();
        ck(small.used() == 0u, "sized reset");
        void* b = small.allocate(64u);
        ck(b == a, "sized reset reuses storage");
    }

    /* Default arena capacity is finite: an oversized request fails closed. */
    {
        arena large;
        ck(large.allocate(1000000u) == (void*)0, "oversized returns null");
        void* ok = large.allocate(32u);
        ck(ok != (void*)0, "still usable after refusal");
    }

    printf("ARENA_API checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
