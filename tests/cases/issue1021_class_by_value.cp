/* Issue #1021: a plain class parameter written without '*' is a value copy.
 * Mutating the parameter inside the callee must not touch the caller's
 * object, including through methods and a value-returning function. */
#include <stdio.h>

class C {
public:
    int v;
    void set(int x) { this->v = x; }
    int get(void) { return this->v; }
};

struct S {
    int v;
};

static void change(C c) { c.v = 99; }

static void change_method(C c) { c.set(42); }

static void change_struct(struct S s) { s.v = 99; }

static void change_ptr(C *c) { c->v = 7; }

static C bump(C c) {
    c.v = c.v + 1;
    return c;
}

int main(void) {
    C c;
    c.v = 1;
    change(c);
    printf("%d\n", c.v);

    C a;
    a.v = 5;
    C b = bump(a);
    printf("%d %d\n", a.v, b.v);

    C d;
    d.v = 3;
    change_method(d);
    printf("%d\n", d.v);

    struct S s;
    s.v = 4;
    change_struct(s);
    printf("%d\n", s.v);

    change_ptr(&d);
    printf("%d\n", d.v);
    return 0;
}
