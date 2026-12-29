#include <stdio.h>

static volatile int idx = 3;

int main(void) {
  int *p = &(int[]){ 10, 20, 30 }[0];
  printf("%d\n", p[idx]);
  return 0;
}
