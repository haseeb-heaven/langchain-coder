#include <cplus/stl.h>

int main(void) {
    list<int, stack> values;
    Error e = Error();
    while (cplus_stl_alloc(stack, 4096u, 16u, &e) != (void*)0) {
    }
    while (cplus_stl_alloc(stack, 16u, 16u, &e) != (void*)0) {
    }
    values.push(1);
    return 0;
}
