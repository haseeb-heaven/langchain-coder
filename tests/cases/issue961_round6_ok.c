#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  for (int k = 0; k < n; k++) v[k] = k + 5;
  int i = argc + 3;
  printf("%d\n", *(v + i - 1));
  int *p = (int *)(v) + 1;
  printf("%d\n", p[2]);
  int *q = ((int *)v) + 1;
  printf("%d\n", q[2]);
  char *c = (char *)(v + 1);
  printf("%d\n", c[8]);
  int zero = argc - 1;
  printf("%d\n", *(zero + v));
  return 0;
}
