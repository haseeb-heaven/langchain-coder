/* spec: VIS-1: passing the function through a forwarding macro does not
 * bypass the private check. */
#include "../provider/provider.hp"

#define APPLY(f, x) f(x)
#define SECRET_FN provider_secret

int main(void) { return APPLY(provider_secret, 2) + APPLY(SECRET_FN, 2); }
