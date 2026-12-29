/* spec: VIS-1: a header-defined object-like alias is still a call site. */
#include "../provider/provider.hp"
#include "../provider/macro_wrapper.hp"

int main(void) { return PROVIDER_SECRET(2); }
