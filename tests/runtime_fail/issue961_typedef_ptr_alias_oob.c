#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  typedef Vec *VP;
  Vec arr[2];
  VP p = arr;
  p[0][0] = 1;
  int i = argc + 1;
  p[i][0] = 99;
  printf("after\n");
  return 0;
}
