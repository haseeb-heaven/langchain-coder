#include <stdio.h>

int main(void) {
    int total = 0;
    int i;
    for (i = 0; i < 10; i++)
        total += i;
    printf("sum=%d\n", total);
    return 0;
}
