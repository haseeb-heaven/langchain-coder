/* Modernized Error API: Error error = Error(); with success(), has_error(),
 * code(), category(), message() and clear().  The legacy method forwarders
 * ok()/failed_now()/what() must keep working. */
#include <string.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"

int main(void) {
    stdlib_set_error_callback((stdlib_error_callback)0);

    Error error = Error();
    if (!error.success() || error.has_error() || error.success() == 0)
        return 1;
    if (error.code() != (int)CPLUS_EXIT_OK ||
        error.category() != STDLIB_CATEGORY_OK ||
        error.message()[0] != '\0')
        return 2;

    error.set(CPLUS_EXIT_BOUNDS, "out of range");
    if (error.success() || !error.has_error())
        return 3;
    if (error.code() != (int)CPLUS_EXIT_BOUNDS ||
        error.category() != STDLIB_CATEGORY_BOUNDS ||
        strcmp(error.message(), "out of range") != 0)
        return 4;

    error.clear();
    if (!error.success() || error.has_error() || error.message()[0] != '\0')
        return 5;

    error.set_category(STDLIB_CATEGORY_RANGE, CPLUS_EXIT_BOUNDS, "range");
    if (error.category() != STDLIB_CATEGORY_RANGE ||
        strcmp(error.message(), "range") != 0)
        return 6;

    Error helper = Error();
    error_fail(&helper, CPLUS_EXIT_RESOURCE, "allocation failed");
    if (helper.success() || helper.category() != STDLIB_CATEGORY_MEMORY)
        return 7;

    Error legacy = Error();
    if (!legacy.ok() || legacy.failed_now())
        return 8;
    legacy.set(CPLUS_EXIT_IO, "read failed");
    if (legacy.ok() || !legacy.failed_now() ||
        strcmp(legacy.what(), "read failed") != 0)
        return 9;
    legacy.clear();
    if (!legacy.ok() || legacy.failed_now() || legacy.what()[0] != '\0')
        return 10;

    print("ERROR_API_MODERN_OK\n");
    return 0;
}
