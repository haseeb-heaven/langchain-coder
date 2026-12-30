#include <stdio.h>

#define SZ(x) sizeof(x)
#define SZ_OBJ sizeof

int main(void) {
  int a[4] = {1, 2, 3, 4};
  printf("%zu\n", sizeof(a[10]));
  printf("%zu\n", sizeof((int[]){1, 2, 3}[5]));
  printf("%zu\n", sizeof a[10]);
  printf("%zu\n", SZ(a[10]));
  printf("%zu\n", SZ_OBJ(a[10]));
  printf("%zu\n", sizeof(*(a + 10)));
  return 0;
}
