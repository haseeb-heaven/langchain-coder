#include <stdio.h>

int main(int argc, char **argv) {
  (void)argv;
  int a[4] = {10, 20, 30, 40};
  int *p = a;
  int k = argc;
  printf("%d\n", *(p - k));
  return 0;
}
