#include <stdio.h>
resource struct Handle { int v; };
void Handle_drop(Handle *h) { printf("drop %d\n", h->v); }
Handle make_handle(int x) { Handle h = {x}; return h; }
int main(void) {
    auto h = make_handle(3);
    printf("v=%d\n", h.v);
    return 0;
}
