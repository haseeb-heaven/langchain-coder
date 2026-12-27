#include "cplus/cplus.h"
#include "fc_semi_macro.h"
int main(void) {
    managed int *p = cplus_new(int);
    *p = 1;
    return *p SEMI
}
