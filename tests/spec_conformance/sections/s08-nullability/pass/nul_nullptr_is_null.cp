/* spec: NULL-2 -- nullptr lowers to the C null pointer constant and is a null
 * constant for the non-null check; CPLUS_NULLABLE permits it. */
#include <stdio.h>
#include <cplus/cplus.h>

int main(void) {
    CPLUS_NULLABLE int *p = nullptr;
    printf("is null %d\n", p == nullptr);
    return 0;
}
