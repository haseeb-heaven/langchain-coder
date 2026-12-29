#include <stdio.h>
class Counter {
    int v;
public:
    Counter(int x) { this->v = x; }
    void drop(void) { printf("drop %d\n", this->v); }
};
int main(void) {
    auto a = Counter(1), b = Counter(2);
    printf("a=%d b=%d\n", a.v, b.v);
    return 0;
}
