/* C+ memory API: datastack<T> LIFO scratch stack. */
#include <stdio.h>
#include <stdint.h>
#include "stdlib/datastack.hp"

typedef struct Pair { int a; int b; } Pair;

static int checks = 0;
static int failures = 0;
static void ck(int cond, const char *name) {
    checks++;
    if (!cond) { failures++; printf("FAIL %s\n", name); }
}

int main(void) {
    /* Target syntax. */
    datastack<int> memory;
    int* first = memory.allocate(); *first = 10;
    int* second = memory.allocate(); *second = 20;
    ck(first != (int*)0 && second != (int*)0, "target pointers");
    ck(*first == 10 && *second == 20, "target values");
    ck(first != second, "distinct pointers");
    ck(((uintptr_t)first & 15u) == 0u, "first alignment");
    ck(((uintptr_t)second & 15u) == 0u, "second alignment");
    ck(memory.deallocate(second) == 0, "target dealloc second");
    ck(memory.deallocate(first) == 0, "target dealloc first");

    /* LIFO enforcement and rejection. */
    int* a = memory.allocate();
    int* b = memory.allocate();
    int* c = memory.allocate();
    ck(a != (int*)0 && b != (int*)0 && c != (int*)0, "lifo alloc");
    ck(*a == 0 && *b == 0 && *c == 0, "zeroed storage");
    *a = 1; *b = 2; *c = 3;
    ck(*a == 1 && *b == 2 && *c == 3, "read write");
    int local = 7;
    ck(memory.deallocate(b) != 0, "out of order rejected");
    ck(memory.deallocate(&local) != 0, "foreign pointer rejected");
    ck(memory.deallocate((int*)0) != 0, "null pointer rejected");
    ck(memory.deallocate(c) == 0, "top dealloc");
    ck(memory.deallocate(b) == 0, "previous dealloc");
    ck(memory.deallocate(b) != 0, "double dealloc rejected");
    ck(memory.deallocate(a) == 0, "last dealloc");
    ck(memory.deallocate(a) != 0, "double final rejected");

    /* Typed storage for a struct and for double. */
    {
        datastack<Pair> pairs;
        Pair* p = pairs.allocate();
        ck(p != (Pair*)0, "pair pointer type");
        if (p != (Pair*)0) { p->a = 4; p->b = 9; }
        ck(p != (Pair*)0 && p->a == 4 && p->b == 9, "pair read write");
        ck(pairs.deallocate(p) == 0, "pair dealloc");
        datastack<double> doubles;
        double* d = doubles.allocate();
        ck(d != (double*)0, "double pointer type");
        if (d != (double*)0) *d = 2.5;
        ck(d != (double*)0 && *d == 2.5, "double read write");
        ck(doubles.deallocate(d) == 0, "double dealloc");
    }

    /* Capacity exhaustion: configured reserve fails closed with NULL. */
    {
        datastack<int> small;
        ck(small.init(512u) == 0, "configure reserve");
        int* last = small.allocate();
        int count = last != (int*)0 ? 1 : 0;
        while (last != (int*)0 && count < 100000) {
            int* next = small.allocate();
            if (next == (int*)0) break;
            last = next;
            count++;
        }
        ck(count > 0 && count < 100000, "allocated until exhaustion");
        ck(small.allocate() == (int*)0, "exhaustion returns null");
        ck(small.deallocate(last) == 0, "dealloc after exhaustion");
        ck(small.allocate() != (int*)0, "reusable after dealloc");
    }

    printf("DATASTACK_API checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
