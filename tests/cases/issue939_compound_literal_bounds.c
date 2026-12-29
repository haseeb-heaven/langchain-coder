#include <stdio.h>

int main(void) {
  volatile int idx = 1;
  int i = idx;
  printf("%d\n", (int[]){ 10, 20, 30 }[i]);
  return 0;
}
