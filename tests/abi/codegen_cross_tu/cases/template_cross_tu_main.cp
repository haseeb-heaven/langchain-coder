#include <stdio.h>
int template_a(void);
int template_b(void);
int main(void) {
  printf("template_cross_tu %d %d\n", template_a(), template_b());
  return 0;
}
