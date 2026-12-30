#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  int i = argc;
  int *p = (int *)v + i;
  i = argc + 2;
  p[2] = 7;
  printf("%d\n", v[3]);
  char *c = (char *)v + i;
  c[12] = 1;
  printf("%d\n", c[12]);
  Vec arr[4];
  int j = argc;
  Vec *pv = arr + j;
  j = 0;
  pv[2][0] = 33;
  printf("%d\n", arr[3][0]);
  return 0;
}
