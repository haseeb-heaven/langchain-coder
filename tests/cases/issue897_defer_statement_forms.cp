/* Issue #897: a deferred body may start with any statement form, not only a
 * block or an identifier. */
#include <stdio.h>

static int flag = 0;

static void cleanup(void) { printf("cleanup\n"); }

static void work(void) {
  defer (cleanup());
  defer ++flag;
  defer *(&flag) = 5;
  printf("body %d\n", flag);
}

int main(void) {
  work();
  printf("after %d\n", flag);
  return 0;
}
