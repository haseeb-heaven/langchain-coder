#include "cplus/cplus.h"
#include "stdlib/error.hp"
struct result_int { int ok; int value; };
static int checked_double(int input, struct result_int *out, Error *why) {
    error_reset(why);
    if (input < 0) {
        error_fail(why, CPLUS_EXIT_CONVERSION, "negative input");
        out->ok = 0; out->value = -1; return STDLIB_FAIL;
    }
    out->ok = 1; out->value = input * 2; return STDLIB_OK;
}
int main(void) {
    Error why = Error();
    struct result_int r;
    int rc = checked_double(-7, &r, &why);
    print("bad", rc, r.ok, why.ok(), why.code(), why.category(), why.what());
    return 0;
}
