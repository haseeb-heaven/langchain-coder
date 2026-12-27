#include "cplus/cplus.h"
#include "stdlib/collections.hp"
int main(void) {
    intmap m = intmap();
    m.put(1, 2);
    m.drop();
    m.drop();
    strmap s = strmap();
    s.put("k", 1);
    s.drop();
    s.drop();
    return m.size() == 0 && s.size() == 0 ? 0 : 1;
}
