/* Regression for #1047: reserve(n) must prevent reallocation for the next n
 * pushes and capacity() must report the slots that can be filled without a
 * new allocation. */
#include <cplus/stl.h>

int main(void) {
    vector<int> v;
    int rc = v.reserve(100);
    size_t cap0 = v.capacity();
    size_t cap_before;
    int i;
    int grew = 0;

    for (i = 0; i < 100; i++) {
        cap_before = v.capacity();
        v.push(i);
        if (v.capacity() != cap_before) grew = 1;
    }
    printf("reserve rc=%d cap_ge=%d cap_stable=%d grew=%d size=%zu last=%d\n",
           rc, cap0 >= 100u, v.capacity() == cap0, grew, v.size(), v.last());

    for (i = 0; i < 10; i++) v.pop();
    cap_before = v.capacity();
    v.push(100);
    printf("pop_push size=%zu cap_stable=%d last=%d\n", v.size(),
           v.capacity() == cap_before, v.last());

    v.erase(0u);
    cap_before = v.capacity();
    v.push(999);
    printf("erase_push size=%zu cap_stable=%d last=%d first=%d\n", v.size(),
           v.capacity() == cap_before, v.last(), v.first());

    vector<int> w;
    rc = w.reserve(3);
    for (i = 0; i < 3; i++) w.push(i + 1);
    cap_before = w.capacity();
    printf("small reserve rc=%d cap_ge=%d cap_stable=%d first=%d last=%d\n", rc,
           w.capacity() >= 3u, w.capacity() == cap_before, w.first(), w.last());
    w.push(4);
    printf("grow size=%zu last=%d\n", w.size(), w.last());
    return 0;
}
