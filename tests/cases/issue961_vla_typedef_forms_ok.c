#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  for (int k = 0; k < n; k++) v[k] = k;
  int i = argc + 1; /* 2 */
  (v)[i] = 7;
  printf("%d\n", (v)[2]);
  Vec *pv = &v;
  (pv)[0][i] = 8;
  printf("%d\n", (pv)[0][2]);
  typedef Vec Arr[2];
  Arr a;
  a[0][i] = 9;
  printf("%d\n", a[0][2]);
  typedef Vec *VP;
  Vec arr[2];
  VP p = arr;
  p[0][i] = 10;
  printf("%d\n", p[0][2]);
  Vec *q = &arr[1];
  q[0][i] = 11;
  printf("%d\n", arr[1][2]);
  int *ip = (int *)v;
  ip[i] = 12;
  printf("%d\n", v[2]);
  Vec **ppv = &pv;
  ppv[0][0][i] = 13;
  printf("%d\n", v[2]);
  return 0;
}
