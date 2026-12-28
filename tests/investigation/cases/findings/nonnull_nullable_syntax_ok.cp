#include <stdio.h>
#include <stddef.h>
#include <cplus/cplus.h>

static void takes(int *CPLUS_NULLABLE p) { (void)p; }

int main(void) {
  int *CPLUS_NULLABLE q = NULL;
  CPLUS_NULLABLE int *r = NULL;
  CPLUS_NULLABLE int *s = nullptr;
  takes(NULL);
  (void)q;
  (void)r;
  printf("%d\n", s == NULL);
  return 0;
}
