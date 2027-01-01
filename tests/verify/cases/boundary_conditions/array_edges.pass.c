#include <stdio.h>

int main(void) {
    int a[4] = {10, 20, 30, 40};
    printf("%d %d %zu\n", a[0], a[3], sizeof(a) / sizeof(a[0]));
    return 0;
}
