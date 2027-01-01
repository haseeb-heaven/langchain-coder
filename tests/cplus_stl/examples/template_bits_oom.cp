#include <cplus/stl.h>

int main(void) {
    bit_vector<stack> bits;
    size_t i = 0u;
    while (i < 64u) {
        bits.push(true);
        ++i;
    }
    error e = error();
    while (cplus_stl_alloc(stack, 4096u, 16u, &e) != (void*)0) {
    }
    while (cplus_stl_alloc(stack, 16u, 16u, &e) != (void*)0) {
    }
    int push_refused = bits.push(true) == -1;
    int insert_refused = bits.insert(0u, false) == -1;
    int ok = push_refused && insert_refused && bits.len() == 64u;
    size_t length = bits.len();
    bits.drop();
    printf("BITS_OOM %d push=%d insert=%d len=%zu\n", ok, push_refused,
           insert_refused, length);
    return 0;
}
