/* spec: VIS-1: a header-defined macro around a public function stays allowed. */
#include <stdio.h>
#include "../provider/provider.hp"
#include "../provider/macro_wrapper.hp"

int main(void) {
  int v = PROVIDER_CALL_PUBLIC(4);
  printf("%d\n", v);
  return v == 11 ? 0 : 1;
}
