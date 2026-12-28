#include "cplus/cplus.h"
int main(void) {
    managed int *p = cplus_new(int);
    *p = 1;
    return *p;
}
