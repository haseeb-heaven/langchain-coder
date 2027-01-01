#include <stdio.h>

int main(void) {
    int a[4] = {1, 2, 3, 4};
    int *p = a;
    int *end = p + 4;
    int count = 0;
    while (p < end) {
        ++p;
        ++count;
    }
    int *q = a;
    int *qend = a + 4;
    int *r = a + 2;
    printf("%d %ld %d\n", count, (long)(qend - q), r[0]);
    return 0;
}
