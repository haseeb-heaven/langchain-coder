/* spec: NULL-2 -- nullptr lowers to the C null pointer constant and is exempt
 * from the null-constant check that NULL and literal 0 trip. */
#include <stdio.h>

int main(void) {
    int *p = nullptr;
    printf("is null %d\n", p == nullptr);
    return 0;
}
