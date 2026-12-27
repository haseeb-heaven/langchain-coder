#include <stdio.h>
int main(void) {
  char buf[8];
  return scanf("%9[a-z]", buf);
}
