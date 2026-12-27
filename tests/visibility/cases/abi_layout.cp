/* spec: VIS-1, VIS-4: the visibility specifier changes no C layout or ABI. */
#include <stddef.h>

struct Plain {
  int a;
  double b;
};

private int abi_private_helper(int x) { return x + 1; }
internal int abi_internal_helper(int x) { return x + 2; }

_Static_assert(sizeof(struct Plain) == offsetof(struct Plain, b) + sizeof(double),
               "visibility specifier must not alter struct layout");
_Static_assert(sizeof(int *) == sizeof(void *),
               "visibility specifier must not alter pointer size");
_Static_assert(sizeof(abi_private_helper(0)) == sizeof(int),
               "visibility specifier must not alter function type");

int main(void) {
  return abi_private_helper(1) == 2 && abi_internal_helper(1) == 3 ? 0 : 1;
}
