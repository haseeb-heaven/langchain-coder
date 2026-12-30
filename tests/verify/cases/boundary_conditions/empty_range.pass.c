#include <stdio.h>

int main(void) {
    int total = 0;
    int i;
    for (i = 3; i < 0; i++)
        total += i;
    printf("count=0 sum=%d\n", total);
    return 0;
}
