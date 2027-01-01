#include <stdio.h>

static volatile int idx = 1;

int main(void) {
  int *p = (int[]){ 10, 20, 30 } + (1 + 1);
  printf("%d\n", p[idx]);
  return 0;
}
