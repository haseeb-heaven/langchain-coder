#include <stddef.h>
#include <cplus/cplus.h>
struct Inner { cplus_nonnull int *p; };
struct Outer { struct Inner in; int x; };
int main(void) { struct Outer o = { { NULL }, 2 }; return o.x; }
