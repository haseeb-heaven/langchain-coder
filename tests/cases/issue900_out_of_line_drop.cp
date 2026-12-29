#include <stdio.h>
class Box {
    int v;
public:
    Box(int x);
    void drop(void);
};
Box::Box(int x) { this->v = x; }
void Box::drop(void) { printf("drop %d\n", this->v); }
int main(void) {
    struct Box b = Box(7);
    printf("v=%d\n", b.v);
    return 0;
}
