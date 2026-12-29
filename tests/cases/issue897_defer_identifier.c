/* Issue #897: a global variable named `defer` is an ordinary C identifier and
 * must not be lowered as a defer statement. */
#include <stdio.h>

int defer = 4;

int main(void) {
  printf("%d\n", defer);
  defer = 9;
  printf("%d\n", defer);
  return 0;
}
