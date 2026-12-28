/* Issue #874: identifiers named `try`/`throw` are legal C and must not be
 * rewritten as exception syntax in Safe mode. */
#include <stdio.h>

struct Pair { int try; int throw; };

int main(void) {
  int try = 5;
  int throw = 6;
  struct Pair p = { 7, 8 };
  try = 9;
  throw = 10;
  printf("%d %d %d %d\n", try, throw, p.try, p.throw);
  return 0;
}
