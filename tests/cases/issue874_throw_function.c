/* Issue #874: a function named `throw` called at statement start is valid C
 * and must not be lowered as a throw statement. */
#include <stdio.h>

static int throw(int x) { return x + 1; }

int main(void) {
  throw(3);
  int y = throw(4);
  printf("%d\n", y);
  return 0;
}
