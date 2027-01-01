/* Compile-time regression for the native string formatter dispatch: string,
 * string_view, temporaries and a struct bit-field operand must all lower
 * cleanly through print/println/print_fmt. */
#include "cplus/cplus.h"
#include "stdlib/string.hp"

struct Packed {
    unsigned int low : 3;
    unsigned int bits : 5;
};

static string make_text(void) {
    return string("made");
}

int main(void) {
    string name = string("Heaven");
    const string named = string("Const");
    string_view view = name.to_view();
    struct Packed packed;
    packed.bits = 5;

    println("Hello, {}", name);
    print("Name: {}\n", name);
    println("view={}", view);
    println("const={}", named);
    println("temp={}", make_text());
    println("trim={}", name.trim());
    println("bitfield={}", packed.bits);
    println("escaped {{{{}}}} literal {}", name);
    return 0;
}
