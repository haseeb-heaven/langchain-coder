#include <stdlib.h>
int main(void) {
    int *p = malloc(4);
    if (!p) return 1;
    int *q = realloc(p, 8);
    if (q) *p = 2;
    free(q);
    return 0;
}
