/* Negative visibility test: application code must not call the internal
 * stdlib helper stdlib_size_normalize_zero through the public header. */
#include <stddef.h>
#include "stdlib/alloc_policy.hp"

int main(void) {
    size_t out = 0;
    return stdlib_size_normalize_zero((size_t)0, (size_t)1, &out);
}
