#include <stddef.h>
#include <cplus/cplus.h>
struct Node { int value; cplus_nonnull int *ptr; };
int main(void) { struct Node n = { .value = 1, .ptr = NULL }; return n.value; }
