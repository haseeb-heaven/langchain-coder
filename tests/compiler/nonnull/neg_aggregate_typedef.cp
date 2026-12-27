#include <stddef.h>
typedef struct { int value; int *ptr; } Node;
int main(void) { Node n = { .value = 1, .ptr = NULL }; return n.value; }
