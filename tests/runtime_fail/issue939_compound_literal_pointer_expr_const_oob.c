#include <stdio.h>

static volatile int idx = 1;

int main(void) {
  const int k = 1; int *p = (int[]){ 10, 20, 30 } + k + k;
  printf("%d\n", p[idx]);
  return 0;
}
