#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  for (int k = 0; k < n; k++) v[k] = k + 5;
  int i = argc;
  int *p = (int *)v + i;
  printf("%d\n", p[0]);
  p += 1;
  printf("%d\n", p[-1]);
  Vec arr[4];
  for (int r = 0; r < 4; r++) arr[r][0] = (r + 1) * 11;
  int j = argc;
  Vec *pv = arr + j;
  printf("%d\n", pv[0][0]);
  pv += 1;
  printf("%d\n", pv[0][0]);
  Vec *q = &arr[1 + 1];
  printf("%d\n", q[0][0]);
  return 0;
}
