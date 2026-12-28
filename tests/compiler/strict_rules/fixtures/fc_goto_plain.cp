#include "cplus/cplus.h"
int f(int c) {
    if (c) goto out;
    c = 1;
out:
    return c;
}
int main(void) { return f(1); }
