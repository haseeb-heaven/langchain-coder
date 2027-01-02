#include <stdio.h>

int main(int argc, char **argv) {
  (void)argv;
  char s[] = "hi";
  int j = argc + 2;
  printf("%d\n", (int)s[j]);
  return 0;
}
