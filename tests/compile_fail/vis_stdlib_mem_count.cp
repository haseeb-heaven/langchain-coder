/* Negative visibility test: application code must not call the internal
 * stdlib helper stdlib_mem_count through the public header. */
#include <stddef.h>
#include "stdlib/memory.hp"

int main(void) {
    (void)stdlib_mem_count((const void *)0, (size_t)1, (size_t *)0);
    return 0;
}
