#include <stdio.h>
int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec v;
  v[0] = 1;
  {
    int v[10];
    v[0] = 2;
    printf("%d\n", v[0]);
  }
  printf("%d\n", v[0]);
  return 0;
}
