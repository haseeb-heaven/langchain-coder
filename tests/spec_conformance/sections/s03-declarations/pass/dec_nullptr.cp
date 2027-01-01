/* spec: DEC-2 -- nullptr is a null pointer constant with no <stddef.h>. */
#include <stdio.h>

int main(void) {
    int *p = nullptr;
    printf("null %d\n", p == 0);
    return 0;
}
