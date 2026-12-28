#include <cplus/cplus.h>
int main(void) { int *p = cplus_alloc(4); if (!p) return 1; cplus_release(p); return 0; }
