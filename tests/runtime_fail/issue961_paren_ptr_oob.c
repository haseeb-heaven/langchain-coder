#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  Vec *pv = &v;
  int i = argc + 3;
  (pv)[0][i] = 99;
  printf("after\n");
  return 0;
}
