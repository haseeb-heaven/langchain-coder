#include <stdio.h>
int main(void) {
  char buf[8];
  return scanf("%%%7s", buf);
}
