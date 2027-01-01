/* spec: VIS-1: #undef of a header macro removes its restriction, so a local
 * function with the same name is ordinary code. */
#include <stdio.h>
#include "../provider/provider.hp"
#include "../provider/wrap.hp"
#undef WRAP

static int WRAP(int x) { return x + 10; }

int main(void) {
  printf("%d\n", WRAP(1));
  return WRAP(1) == 11 ? 0 : 1;
}
