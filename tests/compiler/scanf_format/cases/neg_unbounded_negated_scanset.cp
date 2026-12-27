#include <stdio.h>
int main(void) {
  char buf[8];
  return scanf("%[^a-z]", buf);
}
