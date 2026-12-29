#include <stdio.h>

int main(void) {
  volatile int idx = 1;
  int i = idx;
  int *a = ((int[]){ 10, 20, 30 });
  int *b = (int[]){ 10, 20, 30 } + 1 + 1;
  int *c = &(int[]){ 40, 50, 60 }[1];
  int *d = 1 + (int[]){ 70, 80, 90 };
  printf("%d %d %d %d\n", a[i + 1], b[0], c[i], d[i]);
  return 0;
}
