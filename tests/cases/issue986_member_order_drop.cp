/* Issue #986: members are constructed in declaration order, and a class
 * without its own drop() still destroys its members in reverse order. */
#include <cplus/cplus.h>

class A {
public:
    int v;
    A(void) { this->v = 1; println("A ctor"); }
    void drop(void) { println("A drop", this->v); }
};

class B {
public:
    int v;
    B(void) { this->v = 2; println("B ctor"); }
    void drop(void) { println("B drop", this->v); }
};

class Pair {
public:
    A a;
    B b;
    Pair(void) { println("Pair ctor"); }
};

int main(void) {
    Pair p = Pair();
    println("vals", p.a.v, p.b.v);
    return 0;
}
