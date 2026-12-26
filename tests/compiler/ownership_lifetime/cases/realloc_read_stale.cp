#include <stdlib.h>
int main(void) {
    int *p = malloc(sizeof(int));
    if (!p) return 1;
    *p = 1;
    int *q = realloc(p, 16);
    if (q) {
        int v = p[0];
        (void)v;
        free(q);
    }
    return 0;
}
