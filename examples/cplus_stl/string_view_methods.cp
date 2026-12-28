/* C+ STL 063: borrowed string_view vocabulary, no allocation.
 *
 * A string<data_stack> owns the bytes; string_view<char> is a borrowed
 * pointer + length over them. A direct literal view is caller-managed.
 * Neither view form allocates or frees any byte.
 *
 * Expected stdout (exact):
 *   VIEW 12 12 0 H d
 *   QUERY 1 1 1
 *   LITERAL 7 0 l l 1 1 1
 *   CLEARED 0
 */
#include "cplus/cplus.h"
#include "stdlib/io.hp"
#include "stdlib/ctl/string.hp"
#include "stdlib/no_heap.hp"

int main(void) {
    string<data_stack> owner = "Hello, world";
    const char *raw = owner.c_str();
    string_view<char> view = raw;
    println("VIEW", view.length(), view.size(), (int)view.is_empty(), view.first(), view.last());
    println("QUERY", (int)view.contains("world"), (int)view.starts_with("Hello"),
            (int)view.ends_with("world"));

    string_view<char> literal = "literal";
    println("LITERAL", literal.length(), (int)literal.is_empty(), literal.first(), literal.last(),
            (int)literal.contains("tera"), (int)literal.starts_with("lit"), (int)literal.ends_with("ral"));

    owner.clear();
    println("CLEARED", owner.size());
    owner.drop();
    return 0;
}
