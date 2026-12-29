#include <stdlib.h>
int main(void) {
  int *p = malloc(4 * sizeof(int));
  if (!p) return 1;
  int *q = p;
  q += 1;
  q[4] = 9;
  free(p);
  return 0;
}
