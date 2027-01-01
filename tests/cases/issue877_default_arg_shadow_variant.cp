/* Issue #877 shadowing variant: multiple defaults, defaults referencing a
   global, an enumerator and an earlier defaulted parameter, all with a
   caller local of the same name. */
#include <stdio.h>

enum Mode { BASE = 4 };
static int scale = 10;

static int step(int a, int b = BASE, int c = b * 2) {
  return a * 100 + b * 10 + c;
}

static int concat(int left, int right = scale, int total = left + right) {
  return total;
}

int main(void) {
  int scale = 777;
  int b = 555;
  int right = 999;
  printf("%d %d %d\n", step(1), step(1, 5), concat(6));
  return 0;
}
