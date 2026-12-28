/* spec: EXC-3 -- an indirect call whose target is not proven non-throwing may
 * throw and bypass the cleanup of a live owner inside the try region. */
#include <stdio.h>
#include "cplus/cplus.h"

resource struct Res { int v; };
void Res_drop(Res *self) { printf("drop\n"); }
extern void unresolved_target(void);

int main(void) {
    void (*fp)(void) = unresolved_target;
    try {
        Res r;
        r.v = 1;
        fp();
    } catch (Exception e) {
        printf("caught\n");
    }
    return 0;
}
