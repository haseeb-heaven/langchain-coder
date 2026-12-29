/* Issue #947: scope resolution is per site. A `throw` variable in another
 * function, and a struct member named `throw`, must not stop a real rethrow
 * inside a catch handler from being lowered. */
#include "cplus/cplus.h"
#include <stdio.h>

struct Pair { int throw; };

static int data(void) {
  int throw = 1;
  throw;
  return throw;
}

int main(void) {
  int r = data();
  struct Pair p = { 5 };
  int caught = 0;
  try {
    try {
      throw 42;
    } catch (Exception e) {
      throw;
    }
  } catch (Exception e) {
    caught = e.code;
  }
  printf("%d %d %d\n", r, caught, p.throw);
  return 0;
}
