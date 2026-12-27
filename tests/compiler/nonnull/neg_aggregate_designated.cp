#include <stddef.h>
struct Node { int value; int *ptr; };
int main(void) { struct Node n = { .value = 1, .ptr = NULL }; return n.value; }
