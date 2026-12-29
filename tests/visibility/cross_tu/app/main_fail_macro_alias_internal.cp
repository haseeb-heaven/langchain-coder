/* spec: VIS-2: object-like aliases and forwarding macros do not bypass the
 * internal cross-directory call-site check. */
#include "../provider/provider.hp"

#define INTERNAL provider_internal
#define FORWARD(f, x) f(x)
#define INTERNAL_FN provider_internal

int main(void) { return INTERNAL(2) + FORWARD(provider_internal, 2) + FORWARD(INTERNAL_FN, 2); }
