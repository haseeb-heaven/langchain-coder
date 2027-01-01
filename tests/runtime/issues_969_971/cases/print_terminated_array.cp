/* #969: a NUL-terminated fixed array still prints only its string content. */
#include <cplus/cplus.h>

int main(void) {
    char buf[8] = {'h', 'i', '\0', 'x', 'y', 'z', 'q', 'w'};
    println("{}", buf);
    return 0;
}
