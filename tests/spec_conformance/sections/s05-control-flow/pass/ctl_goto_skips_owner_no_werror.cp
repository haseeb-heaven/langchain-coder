/* spec: CTL-6 -- when the warning is downgraded with --no-werror the program
 * still compiles; the jump runs the destructor of every owner whose scope it
 * leaves before branching. */
#include <stdio.h>

resource struct Res { int v; };
void Res_drop(Res *self) { printf("drop\n"); }

int main(void) {
    if (1) {
        Res r;
        r.v = 1;
        goto out;
    }
out:
    printf("out\n");
    return 0;
}
