/* Embedded NUL bytes are data for the native formatter: both a C+ string_view
 * and a C+ string (pushed through the CTL managed string) print the stored
 * byte count instead of stopping at the first NUL.  The pinned expected file
 * holds the literal NUL bytes. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/string.hp"

int main(void) {
    char raw[5];
    raw[0] = 'a';
    raw[1] = '\0';
    raw[2] = 'b';
    raw[3] = 'c';
    raw[4] = '\0';
    string_view sv = string_view(raw, 4u);
    print("nul-view=[");
    print("{}", sv);
    println("] size={}", sv.size());
    return 0;
}
