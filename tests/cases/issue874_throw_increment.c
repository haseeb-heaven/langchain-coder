/* Issue #874: `throw` as a local variable with ++ / += is valid C and must not
 * be lowered as a throw statement. */
#include <stdio.h>

int main(void) {
  int throw = 1;
  throw++;
  throw += 2;
  printf("%d\n", throw);
  return 0;
}
