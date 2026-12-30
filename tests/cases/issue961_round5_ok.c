#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  for (int k = 0; k < n; k++) v[k] = k + 1;
  int *p = 1 + (int *)v;
  printf("%d\n", p[2]);
  p = p - 1;
  printf("%d\n", p[0]);
  int *q = (int *)v;
  q = q + 1;
  printf("%d\n", q[-1]);
  q += 1;
  printf("%d\n", q[-1]);
  int i = argc + 2;
  *(i + v) = 9;
  int *a = (int *)v, *b = (int *)v;
  b[3] = 5;
  printf("%d\n", a[3]);
  return 0;
}
