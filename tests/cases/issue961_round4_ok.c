#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  for (int k = 0; k < n; k++) v[k] = k;
  int *cp = (int *)v + 1;
  cp[2] = 7;
  short *s = (short *)v;
  s[7] = 1;
  *(v + 3) = 5;
  Vec arr[2];
  for (int r = 0; r < 2; r++)
    for (int k = 0; k < n; k++) arr[r][k] = r * 10 + k;
  Vec *pv = arr;
  pv++;
  int i = argc - 1;
  (&arr[1])[0][i] = 9;
  (&pv[0])[0][i] = 8;
  printf("%d %d %d %d\n", arr[0][2], arr[1][0], v[3], cp[2]);
  return 0;
}
