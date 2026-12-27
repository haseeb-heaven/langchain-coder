#include "cplus/cplus.h"
resource struct R { int id; };
void R_drop(R *r) { r->id = 0; }
int main(void) {
    R a = {1};
    R_drop(&a);
    R_drop(&a);
    return 0;
}
