/* Valid: malloc(n * sizeof *p) must keep the sizeof-dereference operand whole
 * inside the allocation-size guard instead of splitting after `sizeof`. */
#include <stdio.h>
#include <stdlib.h>

int main(void) {
    int *p = malloc(4 * sizeof *p);
    if (!p)
        return 1;
    p[0] = 5;
    printf("%d\n", p[0]);
    free(p);
    return 0;
}
