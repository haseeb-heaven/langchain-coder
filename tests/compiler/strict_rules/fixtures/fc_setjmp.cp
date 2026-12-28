#include <setjmp.h>
int main(void) {
    jmp_buf jb;
    if (setjmp(jb) == 0) longjmp(jb, 1);
    return 0;
}
