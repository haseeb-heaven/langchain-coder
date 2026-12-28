/* spec: EXC-3 -- a helper that calls longjmp is a non-local jump in every
 * caller, including one whose try frame is live. */
#include <setjmp.h>
#include <stdio.h>
#include "cplus/cplus.h"

static jmp_buf jb;
static void escape(void) { longjmp(jb, 1); }

int main(void) {
    if (setjmp(jb) == 0) {
        try {
            escape();
        } catch (Exception e) {
            printf("caught %d\n", e.code);
        }
    }
    return 0;
}
