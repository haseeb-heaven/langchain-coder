#include <stddef.h>
#include <cplus/cplus.h>
typedef struct { int value; cplus_nonnull int *ptr; } Node;
int main(void) { Node n = { .value = 1, .ptr = NULL }; return n.value; }
