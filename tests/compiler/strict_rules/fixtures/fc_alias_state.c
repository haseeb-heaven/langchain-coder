#include <stdlib.h>
int main(void) {
    int *block = malloc(32);
    if (!block) return 1;
    realloc(block, 256);
    block[0] = 7;
    free(block);
    return 0;
}
