/* Regression case for issue #258 (pool policy only).
 *
 * A released slot sits on the thread-local available-slot chain.  When the
 * enclosing scope rewinds, the bump region holding that slot is reclaimed, so
 * the link must be dropped from the chain.  If it survives, the next scope
 * hands it out WITHOUT advancing the bump pointer, and the very next
 * allocation is served from the bump pointer at that same address: two live
 * allocations alias.
 *
 * The check is the allocator invariant itself -- two simultaneously live
 * allocations must return distinct storage, and each must keep its own bytes.
 */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/stl_policies.hp"

int main(void) {
    error status = error();
    unsigned char * CPLUS_NULLABLE slot = (unsigned char *)0;
    unsigned char * CPLUS_NULLABLE first = (unsigned char *)0;
    unsigned char * CPLUS_NULLABLE second = (unsigned char *)0;
    int distinct = 0;

    {
        cplus_stl_scope frame = cplus_stl_scope(pool, &status);
        slot = (unsigned char *)cplus_stl_alloc(pool, 64u, 16u, &status);
        if (slot != (unsigned char *)0) {
            slot[0] = 0x5A;
            cplus_stl_release(pool, slot, 64u, &status);
        }
        frame.drop();
    }

    slot = (unsigned char *)0;
    {
        cplus_stl_scope frame = cplus_stl_scope(pool, &status);
        first = (unsigned char *)cplus_stl_alloc(pool, 64u, 16u, &status);
        second = (unsigned char *)cplus_stl_alloc(pool, 64u, 16u, &status);
        distinct = first != (unsigned char *)0 && second != (unsigned char *)0 &&
                   first != second;
        if (distinct) {
            size_t i;
            for (i = 0; i < 64u; i++) { first[i] = 0x11; second[i] = 0x22; }
            for (i = 0; i < 64u; i++)
                if (first[i] != 0x11 || second[i] != 0x22) distinct = 0;
        }
        frame.drop();
    }

    printf("POOL_REWIND distinct=%d\n", distinct);
    return distinct ? 0 : 1;
}
