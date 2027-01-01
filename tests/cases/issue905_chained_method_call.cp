/* Issue #905: a method call on the class value returned by another method
   call must also be rewritten, not left as C++ member syntax. */
#include <stdio.h>
class Inner {
    int v;
public:
    Inner(int x) { this->v = x; }
    int get(void) { return this->v; }
};
class Outer {
    struct Inner in;
public:
    Outer(int v) { this->in = Inner(v); }
    struct Inner get_inner(void) { return this->in; }
};
int main(void) {
    struct Outer o = Outer(7);
    printf("%d\n", o.get_inner().get());
    return 0;
}
