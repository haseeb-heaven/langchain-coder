#include <stdio.h>
int main(void) {
  char buf[8];
  char buf2[8];
  int n = 0;
  return scanf("%d %7s %7s", &n, buf, buf2);
}
