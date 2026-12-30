/* Issue #986: a class-typed member is constructed before the enclosing
 * constructor body and destroyed by the enclosing drop(). */
#include <cplus/cplus.h>

class Inner {
public:
    int v;
    Inner(void) { this->v = 3; println("Inner ctor"); }
    void drop(void) { println("Inner drop", this->v); }
};

class Outer {
public:
    Inner inner;
    int tag;
    Outer(void) { this->tag = 9; println("Outer ctor"); }
    void drop(void) { println("Outer drop", this->tag); }
};

int main(void) {
    Outer o = Outer();
    println("o.inner.v", o.inner.v);
    return 0;
}
