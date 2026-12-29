#include <stdio.h>

static volatile int idx = 1;

int main(void) {
  int *q = (int[]){ 10, 20, 30 } + 1 + 1;
  printf("%d\n", q[idx]);
  return 0;
}
