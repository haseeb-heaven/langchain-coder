#include <stdio.h>
int calls = 0;
int off(void) { calls++; return 1; }
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  for (int k = 0; k < n; k++) v[k] = k + 1;
  int sum = 0;
  for (int *p = (int *)v + (argc - 1); p < v + n; p++) sum += *p;
  printf("%d\n", sum);
  int *q = (int *)v + off();
  printf("%d %d\n", calls, q[1]);
  int i = 0;
  int *r = (int *)v + i++;
  printf("%d %d\n", i, r[0]);
  Vec arr[4];
  for (int row = 0; row < 4; row++) arr[row][0] = row * 10;
  int j = argc;
  Vec *pv = (Vec *)arr + j;
  int k = argc - 1;
  printf("%d\n", pv[k][0]);
  return 0;
}
