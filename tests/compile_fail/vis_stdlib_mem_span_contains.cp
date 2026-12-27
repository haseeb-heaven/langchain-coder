/* Negative visibility test: application code must not call the internal
 * stdlib helper stdlib_mem_span_contains through the public header. */
#include <stddef.h>
#include "stdlib/memory.hp"

int main(void) {
    return stdlib_mem_span_contains((const void *)0, (size_t)1, (const void *)0, (size_t)0);
}
