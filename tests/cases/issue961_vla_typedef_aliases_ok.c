#include <stdio.h>
int main(int argc, char **argv) {
  (void)argv;
  int n = 4;
  typedef int Vec[n];
  Vec v;
  for (int k = 0; k < n; k++) v[k] = k;
  int i = argc + 1;
  printf("%d %d\n", v[i], v[0]);
  Vec arr[2];
  for (int r = 0; r < 2; r++)
    for (int k = 0; k < n; k++) arr[r][k] = r * 10 + k;
  int j = argc - 1;
  printf("%d %d\n", arr[j][3], arr[0][i]);
  Vec *pv = &v;
  int p = argc - 1;
  printf("%d %d\n", pv[p][2], (*pv)[1]);
  Vec a, b;
  a[0] = 5;
  b[1] = 6;
  typedef Vec Vec2;
  Vec2 w;
  w[2] = 7;
  printf("%d %d %d\n", a[0], b[1], w[2]);
  Vec *row = arr;
  printf("%d\n", row[j][1]);
  return 0;
}
