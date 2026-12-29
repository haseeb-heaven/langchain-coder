/* Issue #902: multi-word template type arguments must stay separate words
   when the instantiated class is emitted, not glue into `unsignedint`. */
#include <stdio.h>
struct Point { int x; int y; };
template <typename T>
struct Box { T value; T get(void) { return this->value; } };
template <typename T>
struct Pair { T first; T second; };
int main(void) {
    struct Box<unsigned int> b;
    b.value = 7u;
    struct Box<long long> l;
    l.value = 9000000000LL;
    struct Pair<long long> p;
    p.first = 3;
    p.second = 4;
    struct Box<struct Point> q;
    q.value.x = 5;
    q.value.y = 6;
    printf("%u %lld %lld %d\n", b.get(), l.get(), p.first + p.second,
           q.value.x + q.value.y);
    return 0;
}
