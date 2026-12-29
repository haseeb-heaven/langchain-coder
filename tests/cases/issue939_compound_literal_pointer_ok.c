#include <stdio.h>

int main(void) {
  volatile int idx = 1;
  int i = idx;
  int *p = (int[]){ 10, 20, 30 };
  printf("%d\n", p[i]);
  return 0;
}
