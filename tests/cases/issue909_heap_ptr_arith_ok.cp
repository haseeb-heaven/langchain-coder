#include <stdio.h>
#include <stdlib.h>

int main(void) {
  int *p = malloc(4 * sizeof(int));
  *(p + 3) = 7;
  printf("%d\n", *(p + 3));
  free(p);
  return 0;
}
