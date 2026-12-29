/* Issue #874: a struct member named `throw` must not disable lowering of a
 * real `throw expr;` statement elsewhere in the same TU. */
#include <cplus/cplus.h>
#include <stdio.h>

struct Pair { int throw; };

int main(void) {
  struct Pair p = { 5 };
  try {
    throw 7;
  } catch (Exception e) {
    (void)e;
    printf("%d\n", p.throw);
    return 0;
  }
  return 0;
}
