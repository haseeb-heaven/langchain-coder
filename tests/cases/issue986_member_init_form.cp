/* Issue #986: a class-typed member initializer is lowered to its constructor
 * symbol, and out-of-line constructors/drop also construct and destroy the
 * class-typed member. */
#include <cplus/cplus.h>

class Inner {
public:
    int v;
    Inner(int x) { this->v = x; println("Inner ctor", x); }
    void drop(void) { println("Inner drop", this->v); }
};

class Solid {
public:
    int v;
    Solid(void) { this->v = 5; println("Solid ctor"); }
    void drop(void) { println("Solid drop", this->v); }
};

class Inline {
public:
    Inner inner = Inner(7);
    Inline(void) { println("Inline ctor"); }
};

class Outer {
public:
    Solid solid;
    int tag;
    Outer(int a);
    void drop(void);
};

Outer::Outer(int a) {
    this->tag = a;
    println("Outer ctor");
}

void Outer::drop(void) { println("Outer drop", this->tag); }

int main(void) {
    Inline i;
    println("inline", i.inner.v);
    Outer o = Outer(4);
    println("outer", o.solid.v);
    return 0;
}
