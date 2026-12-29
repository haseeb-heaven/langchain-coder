#include <stdio.h>

int main(void) {
  int a[3] = { 1, 2, 3 };
  int r = _Generic(1, int: a[0], double: a[10]);
  int z = 0 && a[10];
  int y = 0 ? a[10] : 5;
  int w = 1 || a[10];
  printf("%d %d %d %d\n", r, z, y, w);
  return 0;
}
