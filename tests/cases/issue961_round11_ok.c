#include <stdio.h>
int main(void) {
  int n = 4;
  typedef int Vec[n];
  Vec arr[2];
  arr[0][1] = 7;
  Vec *pv = (Vec *)arr + 0;
  printf("%d\n", (*(pv + 0))[1]);
  char *c = (char *)arr + 32;
  printf("%d\n", c == (char *)arr + 32);
  return 0;
}
