/* spec: VIS-1: a macro wrapper defined in a header is still a call site. */
#include "../provider/provider.hp"
#include "../provider/macro_wrapper.hp"

int main(void) { return PROVIDER_CALL_SECRET(2); }
