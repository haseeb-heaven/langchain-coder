#include <stdio.h>

static volatile int idx = 2;

int main(void) {
  int *p = 1 + (int[]){ 10, 20, 30 };
  printf("%d\n", p[idx]);
  return 0;
}
