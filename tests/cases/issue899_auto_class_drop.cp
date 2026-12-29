#include <stdio.h>
class Counter {
    int v;
public:
    Counter(int x) { this->v = x; }
    int get(void) { return this->v; }
    void drop(void) { printf("drop %d\n", this->v); }
};
int main(void) {
    auto c = Counter(3);
    printf("get=%d\n", c.get());
    return 0;
}
