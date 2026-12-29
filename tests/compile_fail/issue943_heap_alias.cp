#include <stdlib.h>

int main(void) {
  int *p = malloc(4 * sizeof(int));
  int *q = p + 4;
  *q = 1;
  free(p);
  return 0;
}
