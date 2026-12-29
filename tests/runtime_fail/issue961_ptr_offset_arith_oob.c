#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec arr[2];
  Vec *pv = arr + 1;
  int i = argc;
  pv[i][0] = 99;
  printf("after\n");
  return 0;
}
