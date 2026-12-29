/* spec: VIS-1: an object-like alias does not bypass the private check. */
#include "../provider/provider.hp"

#define SECRET provider_secret

int main(void) { return SECRET(2); }
