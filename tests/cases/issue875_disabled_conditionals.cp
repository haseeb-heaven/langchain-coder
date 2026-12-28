/* Issue #875: definitely-disabled preprocessor groups must not be lowered,
 * diagnosed or leak class bindings into live code. */
#include <stdio.h>

#if 0
class Foo {
public:
  int v;
  Foo(int x) { this->v = x; }
};
#endif

#if 0
class Broken {
  int x
  int get( { return x; }
};
#endif

#ifdef NEVER_DEFINED_CONDITIONAL
#elif 0
class AlsoDisabled { int y; };
#endif

int Foo(void) { return 7; }

int main(void) {
  printf("%d\n", Foo());
  return 0;
}
