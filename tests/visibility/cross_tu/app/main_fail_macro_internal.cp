/* spec: VIS-2: a macro wrapper does not bypass an internal call-site check. */
#include "../provider/provider.hp"

#define CALL_INTERNAL(x) provider_internal(x)

int main(void) { return provider_public(2) + CALL_INTERNAL(2); }
