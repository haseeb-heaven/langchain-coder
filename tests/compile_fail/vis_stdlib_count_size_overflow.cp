/* Negative visibility test: application code must not call the internal
 * stdlib helper stdlib_count_size_overflow through the public header. */
#include <stddef.h>
#include "stdlib/alloc_policy.hp"

int main(void) {
    size_t out = 0;
    return stdlib_count_size_overflow((size_t)2, (size_t)3, &out);
}
