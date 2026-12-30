/* Interior view and a copy of it stay dangling after the owner is
 * released, so the write must be rejected at compile time. */
#include "cplus/cplus.h"

int main(void) {
    char *p = cplus_alloc(64);
    int n = 8;
    char *r = p + n;
    char *s = r;
    cplus_release(p);
    s[0] = 'x';
    return 0;
}
