/* Issue #897: real defer statements are still lowered when the translation
 * unit also uses `defer` as an ordinary identifier. */
#include <stdio.h>

int defer = 1;

static void work(void) {
  defer printf("cleanup\n");
  printf("body %d\n", defer);
}

int main(void) {
  work();
  return 0;
}
