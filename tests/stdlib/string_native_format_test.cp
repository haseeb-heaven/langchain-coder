/* Native print/println/print_fmt formatting for the C+ string types.
 *
 * A C+ string, a borrowed string_view and the string values returned by
 * stdlib string operations format directly through `{}` without .c_str();
 * primitive formatting, escaped braces and bit-field operands are unchanged.
 * Exact stdout is pinned in string_native_format_test.expected. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/string.hp"
#include "stdlib/vector_string.hp"

struct Packed {
    unsigned int low : 3;
    unsigned int bits : 5;
};

int main(void) {
    string name = string("Heaven");
    println("Hello, {}", name);
    print("Name: {}\n", name);

    string padded = string("  trimmed  ");
    string trimmed = padded.trim();
    string copied = string("");
    copied.copy_from(&name);
    vector_string parts = string_split_whitespace(&name);
    println("trimmed={}", trimmed);
    println("copied={}", copied);
    println("first={}", parts.first());
    println("last={}", parts.last());

    string_view view = name.to_view();
    println("view={}", view);
    println("plain", name, 7);

    string empty = string("");
    println("empty=[{}]", empty);

    {
        char longbuf[201];
        int i;
        for (i = 0; i < 200; ++i)
            longbuf[i] = 'x';
        longbuf[200] = '\0';
        string longstr = string(longbuf);
        println("long={} len={}", longstr, longstr.size());
    }

    string utf = string("h\xc3\xa9llo \xe2\x9c\x93");
    println("utf={}", utf);

    println("prim {} {} {} {} {} {}", -1, 7u, 5L, 9UL, 3LL, 4ULL);
    println("real {} {} bool {}", 1.5f, 2.25, (_Bool)1);
    println("char {} str {}", 'A', "literal");

    println("escaped {{}} and {{{}}}", 42);

    {
        struct Packed packed;
        packed.low = 1;
        packed.bits = 5;
        println("bitfield {} low {}", packed.bits, packed.low);
    }

    {
        string owner = string("gone");
        string_view stale = owner.to_view();
        owner.drop();
        println("stale=[{}]", stale);
    }
    return 0;
}
