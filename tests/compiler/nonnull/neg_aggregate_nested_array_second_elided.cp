#include <stddef.h>
#include <cplus/cplus.h>
struct Inner { int a; cplus_nonnull int *p; };
struct Outer { struct Inner in[2]; int x; };
static int v = 1;
int main(void) { struct Outer o = { 1, &v, 2, NULL, 3 }; return o.x; }
