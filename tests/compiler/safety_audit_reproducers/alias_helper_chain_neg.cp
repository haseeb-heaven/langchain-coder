#include <cplus/cplus.h>
static int *id(int *x) { return x; }
static int *id2(int *x) { return id(x); }
static void fill(int *dst, int *src) { *dst = *src + 1; }
int main(void) { int x = 1; int *p = &x; fill(id2(p), p); return x; }
