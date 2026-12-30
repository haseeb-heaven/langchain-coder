#include <stdio.h>
#include "cplus/cplus.h"

static int built = 0;
static int dropped = 0;
static int live = 0;

class Item {
    int id;

    Item(int v) {
        this->id = v;
        built++;
        live++;
    }

    int value(void) {
        return this->id;
    }

    void drop(void) {
        dropped++;
        live--;
    }
};

int main(void) {
    int sum = 0;
    int i;
    for (i = 0; i < 2000; i++) {
        Item item = Item(i);
        sum += item.value();
    }
    printf("built=%d dropped=%d live=%d sum=%d\n", built, dropped, live, sum);
    return 0;
}
