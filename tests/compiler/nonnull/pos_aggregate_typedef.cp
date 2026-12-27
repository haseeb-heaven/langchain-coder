#include <stddef.h>
typedef struct { int value; int *ptr; } Node;
static int x = 4;
int main(void) { Node n = { .value = 1, .ptr = &x }; return *n.ptr - 4; }
