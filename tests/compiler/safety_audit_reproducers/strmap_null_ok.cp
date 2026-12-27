#include "cplus/cplus.h"
#include "stdlib/collections.hp"
int main(void) {
    strmap s = strmap();
    int out = 0;
    if (s.put((const char *)0, 3) != -1) return 1;
    if (s.get((const char *)0, &out) != -1) return 2;
    if (s.remove((const char *)0) != -1) return 3;
    return 0;
}
