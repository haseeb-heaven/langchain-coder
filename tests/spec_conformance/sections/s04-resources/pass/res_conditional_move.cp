/* spec: RES-4, RES-5 -- cplus_move in either arm of a conditional expression is
 * an ownership transfer, not an implicit copy. */
#include <stdio.h>
#include <cplus/cplus.h>

resource struct Res { int id; };
void Res_drop(Res *self) { printf("drop %d\n", self->id); }

int main(void) {
    Res a = {1};
    Res b = {2};
    int pick = 1;
    Res c = pick ? cplus_move(a) : cplus_move(b);
    printf("c %d\n", c.id);
    return 0;
}
