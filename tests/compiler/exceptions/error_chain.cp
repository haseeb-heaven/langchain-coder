#include "cplus/cplus.h"
#include "stdlib/error.hp"
static int leaf(int input, Error *why) {
    if (input <= 0) { error_fail(why, CPLUS_EXIT_IO, "leaf refused input"); return STDLIB_FAIL; }
    return STDLIB_OK;
}
static int middle(int input, Error *why) {
    int rc = leaf(input, why);
    if (rc != STDLIB_OK) return rc;
    return leaf(input + 1, why);
}
static int top(int input, Error *why) { return middle(input, why); }
int main(void) {
    Error why = Error();
    int rc = top(0, &why);
    print("top", rc, why.ok(), why.code(), why.category(), why.what());
    return 0;
}
