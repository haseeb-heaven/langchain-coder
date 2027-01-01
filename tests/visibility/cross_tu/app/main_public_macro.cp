/* spec: VIS-1, VIS-2: macro wrappers around public functions stay allowed. */
#include <stdio.h>
#include "../provider/provider.hp"

#define CALL_PUBLIC(x) provider_public(x)

int main(void) {
  int v = CALL_PUBLIC(4);
  printf("%d\n", v);
  return v == 11 ? 0 : 1;
}
