#include <cplus/cplus.h>
struct Node { int value; cplus_nonnull int *ptr; };
int main(void) { struct Node n = {0}; struct Node m = {}; (void)n; (void)m; return 0; }
