#include <stddef.h>
#include <cplus/cplus.h>
struct Holder { cplus_nonnull int *ptrs[2]; };
int main(void) { struct Holder h = { { NULL, NULL } }; return 0; }
