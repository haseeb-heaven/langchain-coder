/* C+ memory API: pool<T> fixed-size slot pool. */
#include <stdio.h>
#include <stdint.h>
#include "stdlib/mempool.hp"

typedef struct Pair { int a; int b; } Pair;

static int checks = 0;
static int failures = 0;
static void ck(int cond, const char *name) {
    checks++;
    if (!cond) { failures++; printf("FAIL %s\n", name); }
}

int main(void) {
    /* Target syntax. */
    pool<int> memory;
    int* first = memory.allocate(); *first = 100;
    int* second = memory.allocate(); *second = 200;
    ck(first != (int*)0 && second != (int*)0, "target pointers");
    ck(*first == 100 && *second == 200, "target values");
    ck(first != second, "distinct slots");
    ck(((uintptr_t)first & 15u) == 0u, "first alignment");
    ck(((uintptr_t)second & 15u) == 0u, "second alignment");
    ck(memory.deallocate(first) == 0, "target dealloc first");
    ck(memory.deallocate(second) == 0, "target dealloc second");

    /* Multiple live allocations, ownership validation and slot reuse. */
    {
        int* a = memory.allocate();
        int* b = memory.allocate();
        int* c = memory.allocate();
        ck(a != (int*)0 && b != (int*)0 && c != (int*)0, "multiple live");
        ck(a != b && b != c && a != c, "live slots distinct");
        ck(*a == 0 && *b == 0 && *c == 0, "zeroed storage");
        *a = 11; *b = 22; *c = 33;
        ck(*a == 11 && *b == 22 && *c == 33, "read write");
        ck(memory.deallocate(b) == 0, "dealloc middle");
        ck(memory.deallocate(b) != 0, "double free rejected");
        int local = 5;
        ck(memory.deallocate(&local) != 0, "foreign pointer rejected");
        ck(memory.deallocate((int*)0) != 0, "null pointer rejected");
        int* reused = memory.allocate();
        ck(reused == b, "slot reused");
        ck(*reused == 0, "reused slot zeroed");
        ck(memory.deallocate(a) == 0, "dealloc a");
        ck(memory.deallocate(c) == 0, "dealloc c");
        ck(memory.deallocate(reused) == 0, "dealloc reused");
        ck(memory.deallocate(reused) != 0, "double free reused rejected");
    }

    /* Typed storage for a struct and for double. */
    {
        pool<Pair> pairs;
        Pair* p = pairs.allocate();
        ck(p != (Pair*)0, "pair pointer type");
        if (p != (Pair*)0) { p->a = 7; p->b = 8; }
        ck(p != (Pair*)0 && p->a == 7 && p->b == 8, "pair read write");
        ck(pairs.deallocate(p) == 0, "pair dealloc");
        pool<double> doubles;
        double* d = doubles.allocate();
        ck(d != (double*)0, "double pointer type");
        if (d != (double*)0) *d = 4.5;
        ck(d != (double*)0 && *d == 4.5, "double read write");
        ck(doubles.deallocate(d) == 0, "double dealloc");
    }

    /* Configured capacity fails closed and recycles released slots. */
    {
        pool<int> capped;
        ck(capped.init(2u) == 0, "configure capacity");
        int* p1 = capped.allocate();
        int* p2 = capped.allocate();
        ck(p1 != (int*)0 && p2 != (int*)0, "capacity allocs");
        ck(capped.allocate() == (int*)0, "capacity exhaustion");
        ck(capped.deallocate(p1) == 0, "capacity dealloc");
        int* p3 = capped.allocate();
        ck(p3 == p1, "capacity slot reuse");
        ck(capped.allocate() == (int*)0, "capacity full again");
        ck(capped.deallocate(p2) == 0, "capacity dealloc p2");
        ck(capped.deallocate(p3) == 0, "capacity dealloc p3");
    }

    printf("POOL_API checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
