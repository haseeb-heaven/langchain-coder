/* #969: printing a tracked heap char buffer without a NUL terminator must not
 * read past the allocation extent. */
#include <stdlib.h>
#include <cplus/cplus.h>

int main(void) {
    char *buf = (char *)malloc(4);
    if (!buf)
        return 1;
    buf[0] = 'a';
    buf[1] = 'b';
    buf[2] = 'c';
    buf[3] = 'd';
    println("{}", buf);
    free(buf);
    return 0;
}
