/* spec: EXC-3 -- a throw raised inside a catch clause is not caught by its
 * own try; when it propagates to the next enclosing handler it may not skip
 * an owner that is live in the enclosing try body. */
#include <stdio.h>
#include "cplus/cplus.h"

resource struct Res { int v; };
void Res_drop(Res *self) { if (self->v) { printf("drop %d\n", self->v); self->v = 0; } }

int main(void) {
    try {
        Res r;
        r.v = 1;
        try {
            throw 1;
        } catch (Exception inner) {
            printf("inner %d\n", inner.code);
            throw 2;
        }
    } catch (Exception outer) {
        printf("outer %d\n", outer.code);
    }
    return 0;
}
