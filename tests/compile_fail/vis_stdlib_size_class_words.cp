/* Negative visibility test: application code must not call the internal
 * stdlib helper stdlib_size_class_words through the public header. */
#include <stddef.h>
#include "stdlib/alloc_policy.hp"

int main(void) {
    size_t out = 0;
    return stdlib_size_class_words((size_t)9, &out);
}
