/* Issue #897: local variables and parameters named `defer` stay identifiers in
 * both declarations and expression position. */
#include <stdio.h>

static int bump(int defer) { return defer + 1; }

int main(void) {
  int defer = 4;
  defer += bump(defer);
  printf("%d\n", defer);
  return 0;
}
