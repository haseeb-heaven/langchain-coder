/* spec: VIS-1, VIS-2, VIS-3 cross-TU call rejection. */
#include <stdio.h>
#include "../provider/provider.hp"

int provider_public(int x);
int same_dir_entry(int x);

int main(void) {
  int v = provider_public(2);
  printf("%d %d\n", v, same_dir_entry(1));
  return (v == 9 && same_dir_entry(1) == 2) ? 0 : 1;
}
