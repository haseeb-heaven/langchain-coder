/* nullptr must be accepted inside stdlib facade headers too. */
#include <stdio.h>
#include "stdlib/bool.hp"

int main(void) {
    int *p = nullptr;
    if (!cplus_bool_true()) return 1;
    if (p != NULL) return 1;
    puts("BOOL_HEADER_NULLPTR_OK");
    return 0;
}
