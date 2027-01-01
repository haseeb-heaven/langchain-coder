/* Issue #947: a bare `throw;` inside a catch handler is a rethrow even when a
 * local variable named `throw` is in scope in the enclosing function. */
#include "cplus/cplus.h"
#include <stdio.h>

int main(void) {
  int throw = 1;
  try {
    try {
      throw "boom";
    } catch (Exception e) {
      printf("inner caught\n");
      throw;
    }
  } catch (Exception e) {
    printf("outer caught after rethrow; var=%d\n", throw);
    return 0;
  }
  printf("RETHROW WAS SWALLOWED\n");
  return 0;
}
