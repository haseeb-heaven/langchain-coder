#include <stdio.h>
class Item {
    int id;
public:
    Item(int i) { this->id = i; }
    int get(void) { return this->id; }
};
int main(void) {
    struct Item items[2] = { Item(3), Item(4) };
    int sum = 0;
    for (auto it : items) sum += it.get();
    printf("sum=%d\n", sum);
    return 0;
}
