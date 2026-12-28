/* Issue #877: a default argument must be evaluated in the declaring scope,
   not pasted into the caller's scope where locals can shadow its names. */
#include <stdio.h>

static int g = 7;
static int f(int a, int b = g + 1) { return a * 10 + b; }
static int h(int a, int b = a + 1) { return a * 10 + b; }

int main(void) {
  int g = 100;
  int a = 42;
  printf("%d %d\n", f(5), h(5));
  return 0;
}
