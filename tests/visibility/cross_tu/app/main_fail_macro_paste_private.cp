/* spec: VIS-1: a token-pasting macro wrapper does not bypass the private check. */
#include "../provider/provider.hp"

#define PASTE(a, b) a##b
#define CALL_SECRET(x) PASTE(provider_, secret)(x)

int main(void) { return CALL_SECRET(2); }
