/* spec: VIS-1: a variadic macro wrapper does not bypass the private check. */
#include "../provider/provider.hp"

#define CALL_SECRET(...) provider_secret(__VA_ARGS__)

int main(void) { return CALL_SECRET(2); }
