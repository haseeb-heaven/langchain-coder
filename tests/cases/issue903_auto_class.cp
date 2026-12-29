#include <stdio.h>
class Owner {
    int id;
public:
    Owner(int i) { this->id = i; }
    int get(void) { return this->id; }
};
static struct Owner make(int id) { struct Owner o = Owner(id); return o; }
int main(void) {
    auto b = make(2);
    printf("b=%d\n", b.get());
    return 0;
}
