#include <stdio.h>
#include "box.hp"
int main(void) {
  Box<int> b;
  b.item = 4;
  printf("%d %d\n", b.twice(), add_twice(3, 5));
  return 0;
}
