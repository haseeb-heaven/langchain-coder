#include <stdio.h>
template <typename T>
T twice(T x) { return x + x; }
int main(void) {
  int x = 3;
  printf("%d %d %d %d\n", twice(3), twice(x + 1), twice(2 * 4), twice(1 + 2));
  return 0;
}
