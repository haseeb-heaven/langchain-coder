#include <cplus/cplus.h>
union U { int x; cplus_nonnull int *p; };
struct S { int tag; union U u; };
int main(void) {
  union U u = { 0 };
  union U u2 = {};
  struct S s = { 1, { 0 } };
  (void)u; (void)u2; (void)s;
  return 0;
}
