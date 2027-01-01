/* spec: RES-4 -- a conditional expression that selects between live resources
 * is an implicit copy, not a transfer. */
#include <stdio.h>

resource struct Res { int id; };
void Res_drop(Res *self) { printf("drop %d\n", self->id); }

int main(void) {
    Res a = {1};
    Res b = {2};
    int pick = 1;
    Res c = pick ? a : b;
    printf("%d\n", c.id);
    return 0;
}
