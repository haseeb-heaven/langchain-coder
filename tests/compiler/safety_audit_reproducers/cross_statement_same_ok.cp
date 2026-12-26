#include <cplus/cplus.h>
#include <stdio.h>
static void write_first(int *p) { *p += 1; }
static void write_second(int *p) { *p += 2; }
int main(void) {
    int x = 1;
    int y = 2;
    int *p = &x;
    write_first(p);
    write_second(p);
    write_first(&y);
    printf("%d %d\n", x, y);
    return 0;
}
