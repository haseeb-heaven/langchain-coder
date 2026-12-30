#include <cplus/cplus.h>

class Inner {
public:
    int v;
    Inner(int x) { this->v = x; }
};

class Outer {
public:
    Inner inner;
    Outer(int a) : inner(a) { println("Outer ctor"); }
};

int main(void) {
    Outer o = Outer(1);
    return 0;
}
