/* Negative visibility test: application code must not call the internal
 * stdlib helper stdlib_mem_transfer through the public header. */
#include <stddef.h>
#include "stdlib/memory.hp"

int main(void) {
    return stdlib_mem_transfer((void **)0, (void **)0, (Error *)0);
}
