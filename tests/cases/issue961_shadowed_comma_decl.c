#include <stdio.h>
int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  v[0] = 1;
  int i = 1;
  {
    int x = 0, v[10];
    v[i] = 2;
    printf("%d %d\n", x, v[1]);
  }
  printf("%d\n", v[0]);
  return 0;
}
