#include "cplus/cplus.h"
#include "fc_semi_macro.h"
int main(void) {
    for (int i = 0; i < 1; i++) {
        managed int *p = cplus_new(int);
        *p = i;
        break SEMI
    }
    return 0;
}
