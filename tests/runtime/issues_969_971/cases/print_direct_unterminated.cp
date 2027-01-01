/* #969: the non-format print() path must respect the same array extent. */
#include <cplus/cplus.h>

int main(void) {
    char buf[4] = {'a', 'b', 'c', 'd'};
    print(buf);
    println();
    return 0;
}
