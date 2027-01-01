#include <stdio.h>
class Counter {
    int v;
public:
    Counter(int x) { this->v = x; }
    int get(void) { return this->v; }
    void drop(void) { printf("drop %d\n", this->v); }
};
int main(void) {
    for (auto d = Counter(3); d.get() < 4; ) {
        printf("get=%d\n", d.get());
        break;
    }
    printf("done\n");
    return 0;
}
