#include <stdio.h>

int main(void) {
  int a[2 * 2];
  a[0] = 1;
  a[1] = 2;
  a[2] = 3;
  a[3] = 4;
  int sum = 0;
  for (int i = 0; i < a.len; i++) {
    volatile int k = i;
    sum += a[k];
  }
  int b[1 << 8];
  b[0] = 5;
  b[255] = 6;
  volatile int last = 255;
  printf("%d %d %d %d\n", (int)a.len, sum, (int)b.len, b[last] + b[0]);
  return 0;
}
