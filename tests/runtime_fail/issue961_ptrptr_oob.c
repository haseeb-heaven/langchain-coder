#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  for (int k = 0; k < n; k++) v[k] = k;
  Vec *pv = &v;
  Vec **ppv = &pv;
  int i = argc + 3;
  ppv[0][0][i] = 99;
  printf("after\n");
  return 0;
}
