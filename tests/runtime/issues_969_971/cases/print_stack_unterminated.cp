/* #969: printing a stack char buffer without a NUL terminator must not read
 * past the array extent. */
#include <cplus/cplus.h>

int main(void) {
    char buf[4] = {'a', 'b', 'c', 'd'};
    println("{}", buf);
    return 0;
}
