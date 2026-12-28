/* spec: VIS-1, VIS-2, VIS-4 */
#include <stdio.h>
#include "../include/module.hp"
#include "../include/sibling.hp"

int main(void) {
  int a = mod_public_internal(1);
  int b = mod_public_private(2);
  int c = sibling_uses_internal(3);
  printf("%d %d %d\n", a, b, c);
  return (a == 12 && b == 104 && c == 1004) ? 0 : 1;
}
