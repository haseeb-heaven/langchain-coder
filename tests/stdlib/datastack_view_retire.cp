/* #278: stdlib_datastack_destroy() must retire DataStack-backed view tokens
 * before the VM mapping is unmapped. */
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/datastack.hp"

int main(void) {
    error e = error();
    stdlib_set_error_callback((stdlib_error_callback)0);

    stdlib_datastack ds;
    if (stdlib_datastack_init_vm(&ds, 4u * 1024u * 1024u, &e) != STDLIB_OK) {
        print("FAIL datastack init");
        return 1;
    }
    {
        unsigned char *p = (unsigned char *)stdlib_datastack_alloc(&ds, 64u, 16u, &e);
        if (p == (unsigned char *)0) {
            print("FAIL datastack alloc");
            return 1;
        }
        unsigned long long token = stdlib_view_register(p, 64u);
        if (token == 0u || !stdlib_view_validate(p, token)) {
            print("FAIL view register");
            return 1;
        }
        stdlib_datastack_destroy(&ds, &e);
        if (stdlib_view_validate(p, token)) {
            print("FAIL view survived datastack destroy");
            return 1;
        }
    }
    print("DATASTACK_DESTROY_VIEW_RETIRE_OK");
    return 0;
}
