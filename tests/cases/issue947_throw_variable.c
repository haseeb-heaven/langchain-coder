/* Issue #947: a bare `throw;` where `throw` is a declared local variable is an
 * ordinary expression statement, not a C+ rethrow. */
#include <stdio.h>

int main(void) {
  int throw = 1;
  throw;
  printf("%d\n", throw);
  return 0;
}
