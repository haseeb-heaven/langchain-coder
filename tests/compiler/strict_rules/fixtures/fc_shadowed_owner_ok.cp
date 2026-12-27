#include "cplus/cplus.h"
resource struct R { int id; };
void R_drop(R *r) { if (r->id) r->id = 0; }
int helper(void) {
    R x = {1};
    {
        R x = {2};
        (void)x;
    }
    return x.id;
}
int main(void) { return helper(); }
