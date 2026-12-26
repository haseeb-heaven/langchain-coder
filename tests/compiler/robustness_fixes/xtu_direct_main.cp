#include <stdio.h>
#include <stdlib.h>
void release_direct(void *p);
int main(void) {
    int *p = malloc(sizeof(int));
    *p = 42;
    release_direct(p);
    printf("%d\n", *p);
    return 0;
}
