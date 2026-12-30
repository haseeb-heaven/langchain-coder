#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  typedef Vec Arr[2];
  Arr a;
  a[0][0] = 1;
  int i = argc + 3;
  a[0][i] = 99;
  printf("after\n");
  return 0;
}
