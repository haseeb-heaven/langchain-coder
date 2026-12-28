/* C+ STL 064: borrowed span view over arena-backed elements.
 *
 * span wraps the unchanged C ABI ctl_span; the wrapper adds the modern
 * len/contains/starts_with/ends_with/is_empty/first/last vocabulary without
 * allocating or freeing anything. stl_span_borrow is the documented
 * caller-managed storage path: the public arena owns every element and
 * reset() reclaims them at once.
 *
 * Expected stdout (exact):
 *   SPAN 4 0 1 4
 *   QUERY 1 1 1
 *   EDGES 10 40
 *   SLICE 2 0 30 40
 *   EMPTY 0 1 1 0
 *   BASELINE 1
 */
#include "cplus/cplus.h"
#include "stdlib/io.hp"
#include "stdlib/arena.hp"
#include "stdlib/cplus_stl_span.hp"
#include "stdlib/no_heap.hp"

int main(void) {
    error e = error();
    arena memory;
    int needle = 30;
    int prefix[2];
    int suffix[2];
    int *items = (int *)memory.allocate(4u * sizeof(int));
    if (items == (int *)0) {
        println("FAILED alloc");
        return 3;
    }
    items[0] = 10;
    items[1] = 20;
    items[2] = 30;
    items[3] = 40;
    prefix[0] = 10;
    prefix[1] = 20;
    suffix[0] = 30;
    suffix[1] = 40;

    span nums = stl_span_borrow(items, 4u, sizeof(int));
    println("SPAN", nums.len(), nums.is_empty(), nums.is_live(), nums.elem_size());
    println("QUERY", nums.contains(&needle, sizeof(int)),
            nums.starts_with(prefix, 2u), nums.ends_with(suffix, 2u));
    println("EDGES", *((int *)nums.first()), *((int *)nums.last()));
    span tail = nums.slice(2u, 2u, &e);
    println("SLICE", tail.len(), tail.is_empty(), *((int *)tail.first()),
            *((int *)tail.last()));
    span none = stl_span_borrow((void *)0, 0u, sizeof(int));
    println("EMPTY", none.len(), none.is_empty(), none.first() == (const void *)0,
            none.contains(&needle, sizeof(int)));
    memory.reset();
    println("BASELINE", memory.used() == 0u);
    return 0;
}
