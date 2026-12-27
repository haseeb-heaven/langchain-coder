/* Negative visibility test: application code must not call the internal
 * stdlib helper stdlib_mem_borrow through the public header. */
#include <stddef.h>
#include "stdlib/memory.hp"

int main(void) {
    return stdlib_mem_borrow((const void *)0, (size_t)0, (size_t)0, 0ULL, (error *)0);
}
