#include <stdio.h>
void write_through(int *p);
int main(void) {
    int x = 1;
    write_through(&x);
    printf("%d\n", x);
    return 0;
}
