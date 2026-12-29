#include <stdio.h>
int main(void) {
    int a = 1, b = 2;
    int *ptrs[2] = { &a, &b };
    printf("len=%d\n", (int)ptrs.len);
    for (int *p : ptrs) printf("%d\n", *p);
    return 0;
}
