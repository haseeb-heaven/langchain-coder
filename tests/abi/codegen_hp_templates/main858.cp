#include <stdio.h>
#include "box2.hp"
int main(void) {
  Box b = Box(40);
  printf("%d\n", b.get());
  return 0;
}
