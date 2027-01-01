#include <cplus/cplus.h>
struct Holder { cplus_nonnull int *ptrs[2]; };
static int v = 1;
int main(void) { struct Holder h = { { &v } }; (void)h; return 0; }
