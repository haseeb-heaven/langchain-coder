#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  for (int k = 0; k < n; k++) v[k] = k;
  int i = argc - 1;
  (&v)[0][i] = 7;
  Vec arr[2];
  for (int r = 0; r < 2; r++)
    for (int k = 0; k < n; k++) arr[r][k] = r * 10 + k;
  typedef Vec *VP;
  VP ps[2];
  ps[0] = &v;
  ps[1] = arr;
  printf("%d %d\n", ps[0][0][i], ps[1][1][i]);
  typedef Vec Arr[2];
  typedef Arr *AP;
  Arr a;
  for (int r = 0; r < 2; r++)
    for (int k = 0; k < n; k++) a[r][k] = r * 10 + k;
  a[1][2] = 42;
  AP p = &a;
  printf("%d\n", (*p)[1][i]);
  int x[10];
  for (int k = 0; k < 10; k++) x[k] = k;
  int *q = (int *)v;
  q = x;
  printf("%d\n", q[5]);
  Vec *pv = &v;
  pv = arr;
  printf("%d\n", pv[1][2]);
  Vec *rp;
  rp = &v;
  printf("%d\n", rp[0][i]);
  return 0;
}
