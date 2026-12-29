#include <stdio.h>

int main(void) {
  volatile int idx = 0;
  int i = idx;
  const int k = 1;
  int *a = (int[]){ 10, 20, 30 } + (1 + 1);
  int *b = (int[]){ 10, 20, 30 } + k + k;
  int *c = ((int[]){ 10, 20, 30 } + 1) + 1;
  int *d = (int *)((int[]){ 10, 20, 30 } + 2);
  int *e = (int[]){ 10, 20, 30 } + 1u + 1u;
  printf("%d %d %d %d %d\n", a[i], b[i], c[i], d[i], e[i]);
  return 0;
}
