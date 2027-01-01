/* spec: VIS-1: a macro wrapper does not bypass a private call-site check. */
#include "../provider/provider.hp"

#define CALL_SECRET(x) provider_secret(x)
#define CALL_SECRET_TWICE(x) CALL_SECRET(x)

int main(void) { return provider_public(4) + CALL_SECRET_TWICE(2); }
