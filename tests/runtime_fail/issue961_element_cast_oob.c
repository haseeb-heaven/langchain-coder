#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  for (int k = 0; k < n; k++) v[k] = k;
  int *p = (int *)v;
  int i = argc + 3;
  p[i] = 99;
  printf("after\n");
  return 0;
}
