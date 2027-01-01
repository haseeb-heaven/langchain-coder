#include <stdio.h>

int main(void) {
  int a[] = {1, 2,};
  int b[] = {[2] = 7};
  int sum = 0;
  for (int i = 0; i < a.len; i++) {
    volatile int k = i;
    sum += a[k];
  }
  int n = 0;
  for (auto x : b) {
    n++;
    sum += x;
  }
  printf("%d %d %d %d\n", (int)a.len, (int)b.len, sum, n);
  return 0;
}
