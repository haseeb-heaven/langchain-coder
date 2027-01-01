#include <stdio.h>
#include <stdlib.h>

int main(void) {
  int *p = malloc(4 * sizeof(int));
  int *q = p + 2;
  q[-2] = 1;
  q[-1] = 2;
  q[0] = 3;
  q[1] = 4;
  printf("%d %d\n", p[0], p[3]);
  free(p);
  return 0;
}
