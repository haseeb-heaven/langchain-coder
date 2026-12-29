#include <stdio.h>

int main(void) {
  int a[4] = {1, 2, 3, 4};
  int *p = a;
  p += 3;
  printf("%d\n", *p);
  return 0;
}
