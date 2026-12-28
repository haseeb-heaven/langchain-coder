/* Negative visibility test: application code must not call the internal
 * stdlib helper stdlib_mem_release through the public header. */
#include <stddef.h>
#include "stdlib/memory.hp"

int main(void) {
    stdlib_mem_release((void **)0);
    return 0;
}
