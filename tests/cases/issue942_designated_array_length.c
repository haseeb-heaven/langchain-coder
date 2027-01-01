#include <stdio.h>

static int m[] = { [1] = 5, [4] = 6 };

int main(void) {
  int c[] = { [4] = 9 };
  volatile int idx = 4;
  int i = idx;
  printf("%zu %d %zu %d\n", sizeof m / sizeof m[0], m[i],
         sizeof c / sizeof c[0], c[i]);
  return 0;
}
