/* Negative visibility test: application code must not call the internal
 * stdlib helper stdlib_mem_capacity through the public header. */
#include <stddef.h>
#include "stdlib/memory.hp"

int main(void) {
    const void *p = (const void *)0;
    return (int)stdlib_mem_capacity(p);
}
