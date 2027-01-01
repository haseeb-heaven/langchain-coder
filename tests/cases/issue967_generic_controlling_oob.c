#include <stdio.h>
int main(void) {
  int a[3] = {1, 2, 3};
  int t = _Generic(a[10], int: 1, default: 0);
  printf("%d\n", t);
  return 0;
}
