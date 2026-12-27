/* Negative visibility test: application code must not call the internal
 * stdlib helper stdlib_mem_bounds through the public header. */
#include <stddef.h>
#include "stdlib/memory.hp"

int main(void) {
    const void *b = (const void *)0;
    size_t s = 0;
    return stdlib_mem_bounds((const void *)0, &b, &s);
}
