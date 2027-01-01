#include <stdio.h>

int main(void) {
  int b[] = {[1 + 1] = 7};
  volatile int idx1 = 1;
  volatile int idx2 = 2;
  printf("%d %d %d\n", b[idx1], b[idx2], (int)b.len);
  return 0;
}
