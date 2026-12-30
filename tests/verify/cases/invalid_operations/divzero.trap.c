/* Bug 25 shape: division by zero must trap deterministically. */
#include <stdio.h>

int main(void) {
    int z = 0;
    int r = 1 / z;
    printf("%d\n", r);
    return 0;
}
