#include <stdlib.h>

int main(int argc, char **argv) {
  (void)argv;
  int *p = malloc(4 * sizeof(int));
  int k = argc + 3;
  int x = *(p + k);
  free(p);
  return x;
}
