#include <cplus/cplus.h>
union U { cplus_nonnull int *p; };
int main(void) { union U u = {}; (void)u; return 0; }
