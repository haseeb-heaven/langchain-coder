/* C+ STL 062: modern methods on a DataStack-backed owning string.
 *
 * Exercises push_back, trim, replace, len, contains, starts_with, ends_with,
 * remove, first, last and is_empty on the public string<data_stack> template.
 * No manual buffer, no separate string engine: every method is additive on
 * the C+ STL string.
 *
 * Expected stdout (exact):
 *   INIT 16 0 32 32
 *   QUERY 1 1 1
 *   TRIM Hello, world 12
 *   REPLACE 1 Hello, C+
 *   PUSH 0 0 Hello, C+! Yes
 *   REMOVE 1 Hello, C+!
 *   FINAL 10 H ! 0 0
 */
#include "cplus/cplus.h"
#include "stdlib/io.hp"
#include "stdlib/ctl/string.hp"
#include "stdlib/no_heap.hp"

int main(void) {
    int failures = 0;
    string<data_stack> text = "  Hello, world  ";
    println("INIT", text.length(), (int)text.is_empty(), (int)text.first(), (int)text.last());
    println("QUERY", (int)text.contains("world"), (int)text.starts_with("  Hello"),
            (int)text.ends_with("world  "));
    text.trim();
    println("TRIM", text.c_str(), text.length());
    println("REPLACE", text.replace("world", "C+"), text.c_str());
    println("PUSH", text.push_back('!'), text.append(" Yes"), text.c_str());
    println("REMOVE", text.remove(" Yes"), text.c_str());
    println("FINAL", text.length(), text.first(), text.last(), (int)text.empty(), (int)text.is_empty());
    text.drop();
    return failures == 0 ? 0 : 1;
}
