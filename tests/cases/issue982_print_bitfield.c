/* Regression #982: print()/println()/print_fmt() accept a struct bit-field.
 *
 * The dispatch guards applied `__typeof__(x)` to the argument, and Clang
 * rejects `__typeof__` (like `sizeof` and `&`) on a bit-field even though
 * varargs integer promotion makes the value printable. */
#include "cplus/cplus.h"

struct S {
    unsigned a : 3;
    int b : 4;
    unsigned long long c : 40;
    _Bool d : 1;
};

int main(void) {
    struct S s;
    s.a = 5;
    s.b = -3;
    s.c = 123456789012ULL;
    s.d = 1;
    print(s.a);
    println();
    print_fmt("{}\n", s.a);
    println(s.b);
    print_fmt("{} {} {}\n", s.a, s.b, s.c);
    println(s.d);
    return 0;
}
