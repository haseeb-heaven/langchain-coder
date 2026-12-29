/* Issue #947: a file-scope variable named `throw` is in scope at a bare
 * `throw;` statement inside main, which must read it rather than rethrow. */
#include <stdio.h>

int throw = 5;

int main(void) {
  throw;
  printf("%d\n", throw);
  return 0;
}
