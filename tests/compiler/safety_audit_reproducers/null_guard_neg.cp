#include "cplus/cplus.h"
static void deref(int *p) { *p = 1; }
int main(void) {
    deref((int *)0);
    return 0;
}
