/* A function template that calls itself must call the monomorphised
 * definition, not the removed template, and one function template may call
 * another.  The struct cases pin deduction from a struct-typed argument: the
 * deduced type keeps its `struct` tag. */
#include <stdio.h>

template <typename T>
T sum_down(T n) {
    if (n <= 0) return 0;
    return n + sum_down(n - 1);
}

template <typename T>
T inc(T v) { return v + 1; }

template <typename T>
T inc_twice(T v) { T once = inc(v); return inc(once); }

struct Pair { int a; int b; };

static int pair_sum(struct Pair p) { return p.a + p.b; }

template <typename T>
int pair_total(T p) { return pair_sum(p); }

template <typename T>
void bump(T *p) { p->a = p->a + 1; }

int main(void) {
    printf("int: %d\n", sum_down(5));
    printf("double: %.1f\n", sum_down(4.5));
    printf("chain: %d %.1f\n", inc_twice(3), inc_twice(1.5));

    struct Pair p = {3, 4};
    printf("pair: %d\n", pair_total(p));
    bump(&p);
    printf("bumped: %d\n", p.a);
    return 0;
}
