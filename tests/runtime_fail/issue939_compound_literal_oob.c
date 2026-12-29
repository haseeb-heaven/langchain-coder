#include <stdio.h>

static volatile int idx = 5;

int main(void) {
  printf("%d\n", (int[]){ 10, 20, 30 }[idx]);
  return 0;
}
