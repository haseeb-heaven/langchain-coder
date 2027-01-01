#include <stdio.h>

int main(void) {
  int a[5] = {1, 2, 3, 4, 5};
  int *p = a + 1;
  int x = p[2];
  p += 2;
  int y = p[0];
  printf("%d %d\n", x, y);
  return 0;
}
