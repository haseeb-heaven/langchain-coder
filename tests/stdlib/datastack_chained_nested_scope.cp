/* #283: dropping an inner chained DataStack scope must not invalidate outer
 * spill allocations. */
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/scoped_mem.hp"

int main(void) {
    error e = error();
    stdlib_datastack_chained c;
    unsigned char * CPLUS_NULLABLE outer = (unsigned char * CPLUS_NULLABLE)0;
    unsigned char * CPLUS_NULLABLE inner = (unsigned char * CPLUS_NULLABLE)0;
    size_t outer_len = 256u * 1024u;

    if (stdlib_datastack_chained_init(&c, 4096u, &e) != STDLIB_OK) {
        print("FAIL init");
        return 1;
    }
    {
        stdlib_datastack_chained_scope outer_scope = stdlib_datastack_chained_scope(&c);
        outer = (unsigned char *)stdlib_datastack_chained_alloc(&c, outer_len, 16u, &e);
        if (outer == (unsigned char *)0) {
            print("FAIL outer alloc");
            return 1;
        }
        for (size_t i = 0; i < outer_len; ++i) outer[i] = (unsigned char)(i & 0xFF);
        if (!stdlib_datastack_chained_is_live(&c, outer)) {
            print("FAIL outer not live");
            return 1;
        }
        {
            stdlib_datastack_chained_scope inner_scope = stdlib_datastack_chained_scope(&c);
            inner = (unsigned char *)stdlib_datastack_chained_alloc(&c, outer_len, 16u, &e);
            if (inner == (unsigned char *)0) {
                print("FAIL inner alloc");
                return 1;
            }
            for (size_t i = 0; i < outer_len; ++i) inner[i] = (unsigned char)(0xA5u ^ (i & 0xFF));
            if (!stdlib_datastack_chained_is_live(&c, inner)) {
                print("FAIL inner not live");
                return 1;
            }
            /* inner_scope drops here */
        }
        if (!stdlib_datastack_chained_is_live(&c, outer)) {
            print("FAIL outer invalidated by inner drop");
            return 1;
        }
        for (size_t i = 0; i < outer_len; ++i) {
            if (outer[i] != (unsigned char)(i & 0xFF)) {
                print("FAIL outer corrupted");
                return 1;
            }
        }
        if (stdlib_datastack_chained_is_live(&c, inner)) {
            print("FAIL inner still live");
            return 1;
        }
        /* outer_scope drops here */
    }
    if (stdlib_datastack_chained_is_live(&c, outer)) {
        print("FAIL outer live after outer drop");
        return 1;
    }
    stdlib_datastack_chained_destroy(&c, &e);
    print("CHAINED_NESTED_SCOPE_OK");
    return 0;
}
