#include <stdio.h>
static void write_through(int *p) { *p = 42; }
int main(void) {
    int x = 1;
    write_through(&x);
    printf("%d\n", x);
    return 0;
}
