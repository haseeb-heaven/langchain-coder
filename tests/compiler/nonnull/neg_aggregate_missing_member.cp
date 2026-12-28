#include <cplus/cplus.h>
struct Node { int value; cplus_nonnull int *ptr; };
int main(void) { struct Node n = { .value = 1 }; (void)n; return 0; }
