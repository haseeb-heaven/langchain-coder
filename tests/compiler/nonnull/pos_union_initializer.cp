#include <cplus/cplus.h>
union U { cplus_nonnull int *p; int *q; };
union V { int *p; cplus_nonnull int *q; };
struct S { int x; union U u; };
static int v = 1;
int main(void) {
  union U u = { .q = &v };
  union V w = { &v };
  struct S s = { 1, { .q = &v } };
  (void)u; (void)w; (void)s;
  return 0;
}
