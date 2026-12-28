#include <cplus/cplus.h>
struct Inner { cplus_nonnull int *p; };
struct Outer { struct Inner in; int x; };
static int v = 5;
int main(void) { struct Outer o = { &v, 2 }; return *o.in.p - 5; }
