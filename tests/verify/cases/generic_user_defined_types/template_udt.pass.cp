#include <stdio.h>

typedef struct Point {
    int x;
    int y;
} Point;

template <typename T>
struct Box {
    T value;

    T get(void) {
        return this->value;
    }
};

int main(void) {
    Box<Point> box;
    box.value.x = 3;
    box.value.y = 4;
    Point p = box.get();
    printf("x=%d y=%d size=%zu\n", p.x, p.y, sizeof(Box<Point>));
    return 0;
}
