/* spec: VIS-1: an object-like token-pasting macro does not bypass the private check. */
#include "../provider/provider.hp"

#define SEC provider_##secret

int main(void) { return SEC(2); }
