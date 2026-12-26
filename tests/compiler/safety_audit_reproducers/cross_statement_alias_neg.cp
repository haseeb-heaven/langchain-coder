#include <cplus/cplus.h>
static void write_first(int *p) { *p += 1; }
static void write_second(int *q) { *q += 2; }
int main(void) {
    int x = 1;
    int *p = &x;
    int *q = p;
    write_first(p);
    write_second(q);
    return x;
}
