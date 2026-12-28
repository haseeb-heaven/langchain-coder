#include <stdio.h>
class Box {
public:
  int item;
  int doubled(void) { return this->item + this->item; }
};
template <typename T>
T twice(T x) { return x + x; }
int main(void) {
  Box b;
  b.item = 21;
  printf("%d\n", twice(b.doubled()));
  return 0;
}
