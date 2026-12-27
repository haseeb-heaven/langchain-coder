#include <stddef.h>
struct Inner { int *p; };
struct Outer { struct Inner in; int x; };
int main(void) { struct Outer o = { .in.p = NULL, .x = 2 }; return o.x; }
