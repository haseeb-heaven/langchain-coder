/* Issue #875: branches after a definitely-taken branch (#if 1 / #elif 1)
 * are dead and must not leak C+ bindings into live code. */
#include <stdio.h>

#if 1
int Foo(void) { return 7; }
#else
class Foo {
public:
  int v;
  Foo(int x) { this->v = x; }
};
#endif

#if 0
class Bar { public: int v; };
#elif 1
int Bar(void) { return 9; }
#else
class Bar {
public:
  int v;
  Bar(int x) { this->v = x; }
};
#endif

int main(void) {
  printf("%d %d\n", Foo(), Bar());
  return 0;
}
