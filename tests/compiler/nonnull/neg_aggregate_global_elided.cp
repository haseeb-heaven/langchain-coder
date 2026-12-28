#include <stddef.h>
#include <cplus/cplus.h>
struct Inner { cplus_nonnull int *p; };
struct Outer { struct Inner in; int x; };
struct Outer g = { NULL, 2 };
int main(void) { return g.x; }
