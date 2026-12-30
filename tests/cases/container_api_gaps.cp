/* Container API gaps closed by the AGENT 4 audit: std::string-style parity
 * for the generated sequence containers (vector, deque, list) — resize,
 * reserve/capacity on the node-chunked vector, emplace_back and swap. */
#include <cplus/stl.h>

int main(void) {
    vector<int> v;
    vector<int> w;
    deque<int> d;
    deque<int> e;
    list<int> l;
    list<int> m;
    int rc;

    v.push(1);
    v.push(2);
    rc = v.resize(4, 9);
    printf("vec_resize_grow rc=%d size=%zu mid=%d last=%d\n", rc, v.size(),
           v.get(2), v.last());
    rc = v.resize(2, 0);
    printf("vec_resize_shrink rc=%d size=%zu last=%d\n", rc, v.size(), v.last());
    rc = v.reserve(64);
    printf("vec_reserve rc=%d cap_ok=%d\n", rc, v.capacity() >= 64u);
    v.emplace_back(7);
    printf("vec_emplace size=%zu last=%d\n", v.size(), v.last());
    w.push(100);
    rc = v.swap(&w);
    printf("vec_swap rc=%d first=%d other_size=%zu\n", rc, v.first(), w.size());

    d.push_back(1);
    d.push_back(2);
    rc = d.resize(5, 3);
    printf("deque_resize rc=%d size=%zu last=%d\n", rc, d.size(), d.last());
    rc = d.resize(1, 0);
    printf("deque_shrink rc=%d size=%zu\n", rc, d.size());
    e.push_back(9);
    rc = d.swap(&e);
    printf("deque_swap rc=%d first=%d other_size=%zu\n", rc, d.first(),
           e.size());

    {
        int values_arr[3] = {4, 5, 6};
        span<int> view(values_arr, 3);
        string_view<char> sv = "hello";
        printf("span_data size=%zu ok=%d at1=%d\n", view.size(),
               view.data() == values_arr, view.at(1));
        printf("view_data size=%zu ok=%d\n", sv.size(),
               sv.data() != (const char*)0 && sv.data()[0] == 'h');
    }
    l.push_back(1);
    rc = l.resize(3, 4);
    printf("list_resize rc=%d size=%zu last=%d\n", rc, l.size(), l.last());
    m.push_back(8);
    rc = l.swap(&m);
    printf("list_swap rc=%d first=%d other_size=%zu\n", rc, l.first(), m.size());
    return 0;
}
