/* spec: EXC-3 -- a longjmp across a live try frame skips the cleanup that pops
 * the thread-local exception frame, leaving a stale handler behind. */
#include <setjmp.h>
#include <stdio.h>
#include "cplus/cplus.h"

static jmp_buf jb;

int main(void) {
    if (setjmp(jb) == 0) {
        try {
            longjmp(jb, 1);
        } catch (Exception e) {
            printf("caught %d\n", e.code);
        }
    }
    return 0;
}
