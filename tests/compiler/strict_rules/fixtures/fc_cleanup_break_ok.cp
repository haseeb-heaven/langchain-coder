#include "cplus/cplus.h"
int main(void) {
    for (int i = 0; i < 1; i++) {
        managed int *p = cplus_new(int);
        *p = i;
        if (*p == 0) break;
    }
    return 0;
}
