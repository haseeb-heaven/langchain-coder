#include <stdio.h>
#include <stdlib.h>
int main(void) {
  int *p = malloc(4 * sizeof(int));
  if (!p) return 1;
  for (int i = 0; i < 4; i++) p[i] = i;
  int *q = p;
  q += 1;
  q[1] = 7;
  int *r = &p[1];
  r[2] = 9;
  printf("%d %d %d\n", p[0], p[2], p[3]);
  free(p);
  return 0;
}
