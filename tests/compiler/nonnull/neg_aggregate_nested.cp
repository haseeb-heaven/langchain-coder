#include <stddef.h>
struct Inner { int *p; };
struct Outer { struct Inner in; int x; };
int main(void) { struct Outer o = { { NULL }, 2 }; return o.x; }
