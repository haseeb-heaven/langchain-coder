/* spec: VIS-2: internal caller in the declaring directory, compiled by
 * absolute path (regression for relative-vs-absolute directory comparison). */
#include "module.hp"

int main(void) { return mod_internal(2) == 3 ? 0 : 1; }
