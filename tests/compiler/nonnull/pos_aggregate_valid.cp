#include <stddef.h>
struct Node { int value; int *ptr; };
static int x = 3;
int main(void) { struct Node n = { 1, &x }; return *n.ptr - 3; }
