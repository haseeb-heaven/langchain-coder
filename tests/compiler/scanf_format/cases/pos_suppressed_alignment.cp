#include <stdio.h>
int main(void) {
  char buf[8];
  return scanf("%*s %7s", buf);
}
