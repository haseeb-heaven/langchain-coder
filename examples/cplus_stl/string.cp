/* C+ STL side by side: string
 *
 * C++:
 *   string greeting = "Hello";
 *   greeting.append(", world");
 *   size_t word_position = greeting.find("world");
 *
 * C+: the literal C+ template adds arena storage. Segmented growth keeps
 * existing character addresses stable and uses no process heap.
 *   string<arena> greeting = "Hello";
 *   greeting.append(", world");
 *
 * Expected stdout (exact):
 *   TEXT Hello, world SIZE 12
 *   SAME true FIND 7
 */
#include "stdlib/ctl/string.hp"

int main(void) {
    string<arena> greeting = "Hello";
    greeting.append(", world");
    size_t text_size = greeting.size();
    bool same_text = greeting.compare("Hello, world");
    long word_position = greeting.find("world");
    println("TEXT {} SIZE {}", greeting, text_size);
    println("SAME {} FIND {}", same_text, word_position);

    string<arena> growing = "A";
    unsigned long anchor = (unsigned long)growing.c_str();
    size_t i = 0u;
    while (i < 64u) {
        growing.push('B');
        ++i;
    }
    return anchor == (unsigned long)growing.c_str() ? 0 : 1;
}
