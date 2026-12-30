#include <stdio.h>
int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  v[2] = 9;
  int *p = (int *)v + 3;
  printf("%d\n", *(p - 1));
  char *c = (char *)v + 6;
  c[0] = 1;
  printf("%d\n", c[0]);
  Vec arr[4];
  arr[2][0] = 77;
  int i = 1;
  Vec *pv = (Vec *)arr + i;
  int j = 1;
  printf("%d\n", (*(pv + j))[0]);
  return 0;
}
