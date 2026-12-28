#include <stdio.h>

static int inc(int x);
int add3(int x) { return x + 3; }

int main(void) {
  int inc = 5;
  auto v = inc;
  auto fp = add3;
  printf("auto_shadow %d %zu %d\n", v, sizeof(v), fp(9));
  return 0;
}
