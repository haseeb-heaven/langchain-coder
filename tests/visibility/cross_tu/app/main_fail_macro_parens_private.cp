/* spec: VIS-1: a parenthesized designator does not bypass the private check. */
#include "../provider/provider.hp"

#define CALL_SECRET(x) (provider_secret)(x)

int main(void) { return CALL_SECRET(2); }
