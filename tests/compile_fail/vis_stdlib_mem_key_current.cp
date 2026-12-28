/* Negative visibility test: application code must not call the internal
 * stdlib helper stdlib_mem_key_current through the public header. */
#include <stddef.h>
#include "stdlib/memory.hp"

int main(void) {
    return stdlib_mem_key_current((const void *)0, 0ULL);
}
