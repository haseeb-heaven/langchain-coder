/* Issue #874: whitespace before an operator must not turn an identifier
 * named `throw` into a throw statement. */
#include <stdio.h>

int main(void) {
  int throw = 1;
  throw ++;
  printf("%d\n", throw);
  throw --;
  printf("%d\n", throw);
  return 0;
}
