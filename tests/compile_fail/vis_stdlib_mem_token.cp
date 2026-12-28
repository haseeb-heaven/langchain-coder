/* Negative visibility test: application code must not call the internal
 * stdlib helper stdlib_mem_token through the public header. */
#include <stddef.h>
#include "stdlib/memory.hp"

int main(void) {
    (void)stdlib_mem_token((const void *)0);
    return 0;
}
