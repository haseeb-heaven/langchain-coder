/* spec: VIS-1, VIS-2: variadic and token-pasting wrappers around public
 * functions stay allowed. */
#include <stdio.h>
#include "../provider/provider.hp"

#define CALL_PUBLIC(...) provider_public(__VA_ARGS__)
#define PASTE(a, b) a##b

int main(void) {
  int v = CALL_PUBLIC(PASTE(4, 0) / 10);
  printf("%d\n", v);
  return v == 11 ? 0 : 1;
}
