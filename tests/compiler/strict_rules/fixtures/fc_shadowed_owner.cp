#include "cplus/cplus.h"
void release_it(int **p) { cplus_release(*p); }
int helper(int c) {
    /*cplus$own:p:release_it*/
    int *p = cplus_alloc(sizeof(int));
    *p = 1;
    if (c) {
        managed int *p = cplus_new(int);
        *p = 2;
        return *p;
    }
    release_it(&p);
    return 0;
}
int main(void) { return helper(1); }
