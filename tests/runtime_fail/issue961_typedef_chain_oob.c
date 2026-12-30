#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  typedef Vec Vec2;
  Vec2 w;
  int i = argc + 3;
  w[i] = 99;
  printf("after\n");
  return 0;
}
