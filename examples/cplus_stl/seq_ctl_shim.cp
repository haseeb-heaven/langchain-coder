/* C+ STL sequence extensions: one-time C ABI shim for vendored CTL.
 *
 * Built once with --legacy-c.  Every CTL allocation is a thread DataStack
 * bump (see stdlib/datastack.hp); CTL frees are never called, so bytes are
 * reclaimed by one enclosing scope rewind.  No heap allocator is involved.
 * The C+ headers own only opaque handles and publish C++/C+ method names.
 */
#include "cplus/cplus.h"
#include "stdlib/datastack.hp"
#include "stdlib/scoped_mem.hp"
#include <stdlib.h>
#include <string.h>

/* CTL node/deque frees are no-ops: bytes stay live until one DataStack
 * scope rewind.  Defined once here, like examples/cplus_syntax/ctl_datastack_shim.cp. */
void free(void *pointer) {
    (void)pointer;
}

typedef struct SeqDsHeader {
    size_t requested;
} SeqDsHeader;

#define SEQ_DS_PREFIX ((size_t)16)

static void *seq_ds_take(size_t bytes) {
    SeqDsHeader header;
    void *raw;
    error allocation_error = error();
    raw = stdlib_datastack_alloc(stdlib_thread_datastack(&allocation_error), bytes + SEQ_DS_PREFIX,
                                 16u, &allocation_error);
    if (raw == (void *)0)
        return (void *)0;
    header.requested = bytes;
    memcpy(raw, &header, sizeof(header));
    return (void *)((unsigned char *)raw + SEQ_DS_PREFIX);
}

static void *seq_ds_realloc(void *old_pointer, size_t bytes) {
    SeqDsHeader header;
    void *fresh;
    size_t copy_bytes;
    if (old_pointer == (void *)0)
        return seq_ds_take(bytes);
    memcpy(&header, (const unsigned char *)old_pointer - SEQ_DS_PREFIX, sizeof(header));
    fresh = seq_ds_take(bytes);
    if (fresh == (void *)0)
        return (void *)0;
    copy_bytes = header.requested < bytes ? header.requested : bytes;
    memcpy(fresh, old_pointer, copy_bytes);
    return fresh;
}

#define malloc(n) seq_ds_take(n)
#define calloc(n, s) seq_ds_take((n) * (s))
#define realloc(p, n) seq_ds_realloc((p), (n))

#define POD
#define T int
#include <ctl/vector.h>
#define POD
#define T int
#include <ctl/deque.h>
#define POD
#define T int
#include <ctl/list.h>
#define POD
#define T int
#include <ctl/forward_list.h>
#define POD
#define T int
#define N 8
#include <ctl/array.h>
#undef A
#undef I
#undef GI
#define POD
#define T int
#define N 16
#include <ctl/inplace_vector.h>
#undef N
#include <ctl/bvector.h>
#undef realloc
#undef calloc
#undef malloc

/* ---- vector --------------------------------------------------------------- */
void *seq_vector_create(size_t capacity) {
    vec_int *c = (vec_int *)seq_ds_take(sizeof(vec_int));
    if (c == (vec_int *)0)
        return (void *)0;
    *c = vec_int_init();
    if (capacity > 0u)
        vec_int_reserve(c, capacity);
    return (void *)c;
}

void seq_vector_push(void *h, int v) {
    vec_int_push_back((vec_int *)h, v);
}

void seq_vector_pop(void *h) {
    vec_int_pop_back((vec_int *)h);
}

size_t seq_vector_size(void *h) {
    return vec_int_size((vec_int *)h);
}

int seq_vector_at(void *h, size_t i) {
    return *vec_int_at((vec_int *)h, i);
}

void seq_vector_insert(void *h, size_t i, int v) {
    vec_int_insert_index((vec_int *)h, i, v);
}

void seq_vector_erase(void *h, size_t i) {
    vec_int_erase_index((vec_int *)h, i);
}

void seq_vector_clear(void *h) {
    vec_int_clear((vec_int *)h);
}

/* ---- array (fixed N=8) ---------------------------------------------------- */
void *seq_array_create(void) {
    arr8_int *c = (arr8_int *)seq_ds_take(sizeof(arr8_int));
    if (c == (arr8_int *)0)
        return (void *)0;
    *c = arr8_int_init();
    return (void *)c;
}

int seq_array_at(void *h, size_t i) {
    return *arr8_int_at((arr8_int *)h, i);
}

void seq_array_set(void *h, size_t i, int v) {
    arr8_int_set((arr8_int *)h, i, v);
}

void seq_array_fill(void *h, int v) {
    arr8_int_fill((arr8_int *)h, v);
}

void seq_array_clear(void *h) {
    arr8_int_clear((arr8_int *)h);
}

/* ---- deque ---------------------------------------------------------------- */
void *seq_deque_create(void) {
    deq_int *c = (deq_int *)seq_ds_take(sizeof(deq_int));
    if (c == (deq_int *)0)
        return (void *)0;
    *c = deq_int_init();
    return (void *)c;
}

void seq_deque_push_back(void *h, int v) {
    deq_int_push_back((deq_int *)h, v);
}

void seq_deque_pop_back(void *h) {
    deq_int_pop_back((deq_int *)h);
}

void seq_deque_push_front(void *h, int v) {
    deq_int_push_front((deq_int *)h, v);
}

void seq_deque_pop_front(void *h) {
    deq_int_pop_front((deq_int *)h);
}

size_t seq_deque_size(void *h) {
    return deq_int_size((deq_int *)h);
}

int seq_deque_at(void *h, size_t i) {
    return *deq_int_at((deq_int *)h, i);
}

void seq_deque_insert(void *h, size_t i, int v) {
    deq_int_insert_index((deq_int *)h, i, v);
}

void seq_deque_erase(void *h, size_t i) {
    deq_int_erase_index((deq_int *)h, i);
}

void seq_deque_clear(void *h) {
    deq_int_clear((deq_int *)h);
}

/* ---- list ----------------------------------------------------------------- */
void *seq_list_create(void) {
    list_int *c = (list_int *)seq_ds_take(sizeof(list_int));
    if (c == (list_int *)0)
        return (void *)0;
    *c = list_int_init();
    return (void *)c;
}

void seq_list_push_back(void *h, int v) {
    list_int_push_back((list_int *)h, v);
}

void seq_list_pop_back(void *h) {
    list_int_pop_back((list_int *)h);
}

void seq_list_push_front(void *h, int v) {
    list_int_push_front((list_int *)h, v);
}

void seq_list_pop_front(void *h) {
    list_int_pop_front((list_int *)h);
}

size_t seq_list_size(void *h) {
    return ((list_int *)h)->size;
}

int seq_list_at(void *h, size_t i) {
    list_int_node *node = ((list_int *)h)->head;
    size_t index = 0u;
    while (node != (list_int_node *)0 && index < i) {
        node = node->next;
        index++;
    }
    return node == (list_int_node *)0 ? 0 : node->value;
}

void seq_list_insert(void *h, size_t i, int v) {
    list_int *c = (list_int *)h;
    list_int_it position = list_int_begin(c);
    list_int_it_advance(&position, (long)i);
    list_int_insert(&position, v);
}

void seq_list_erase(void *h, size_t i) {
    list_int *c = (list_int *)h;
    list_int_it position = list_int_begin(c);
    list_int_it_advance(&position, (long)i);
    list_int_erase(&position);
}

void seq_list_clear(void *h) {
    list_int_clear((list_int *)h);
}

/* ---- forward_list --------------------------------------------------------- */
void *seq_forward_list_create(void) {
    slist_int *c = (slist_int *)seq_ds_take(sizeof(slist_int));
    if (c == (slist_int *)0)
        return (void *)0;
    *c = slist_int_init();
    return (void *)c;
}

void seq_forward_list_push_front(void *h, int v) {
    slist_int_push_front((slist_int *)h, v);
}

void seq_forward_list_pop_front(void *h) {
    slist_int_pop_front((slist_int *)h);
}

size_t seq_forward_list_size(void *h) {
    slist_int_node *node = ((slist_int *)h)->head;
    size_t count = 0u;
    while (node != (slist_int_node *)0) {
        count++;
        node = node->next;
    }
    return count;
}

int seq_forward_list_at(void *h, size_t i) {
    slist_int_node *node = ((slist_int *)h)->head;
    size_t index = 0u;
    while (node != (slist_int_node *)0 && index < i) {
        node = node->next;
        index++;
    }
    return node == (slist_int_node *)0 ? 0 : node->value;
}

void seq_forward_list_insert(void *h, size_t i, int v) {
    slist_int *c = (slist_int *)h;
    if (i == 0u) {
        slist_int_push_front(c, v);
        return;
    }
    slist_int_it position = slist_int_begin(c);
    slist_int_it_advance(&position, (long)(i - 1u));
    slist_int_insert_after(&position, v);
}

void seq_forward_list_erase(void *h, size_t i) {
    slist_int *c = (slist_int *)h;
    if (i == 0u) {
        slist_int_pop_front(c);
        return;
    }
    slist_int_node *previous = c->head;
    size_t index = 1u;
    while (previous != (slist_int_node *)0 && index < i) {
        previous = previous->next;
        index++;
    }
    if (previous != (slist_int_node *)0)
        slist_int_erase_after(c, previous);
}

void seq_forward_list_clear(void *h) {
    slist_int_clear((slist_int *)h);
}

/* ---- inplace_vector (fixed N=16) ------------------------------------------ */
void *seq_inplace_vector_create(void) {
    inplace_vec16_int *c = (inplace_vec16_int *)seq_ds_take(sizeof(*c));
    if (c == (inplace_vec16_int *)0)
        return (void *)0;
    *c = inplace_vec16_int_init();
    return (void *)c;
}

void seq_inplace_vector_push_back(void *h, int v) {
    inplace_vec16_int *c = (inplace_vec16_int *)h;
    if (c == (inplace_vec16_int *)0 || inplace_vec16_int_size(c) >= 16u)
        return;
    inplace_vec16_int_push_back(c, v);
}

void seq_inplace_vector_pop_back(void *h) {
    inplace_vec16_int *c = (inplace_vec16_int *)h;
    if (c == (inplace_vec16_int *)0 || inplace_vec16_int_size(c) == 0u)
        return;
    inplace_vec16_int_pop_back(c);
}

size_t seq_inplace_vector_size(void *h) {
    inplace_vec16_int *c = (inplace_vec16_int *)h;
    return c == (inplace_vec16_int *)0 ? 0u : inplace_vec16_int_size(c);
}

int seq_inplace_vector_at(void *h, size_t i) {
    inplace_vec16_int *c = (inplace_vec16_int *)h;
    int *slot;
    if (c == (inplace_vec16_int *)0 || i >= inplace_vec16_int_size(c))
        return 0;
    slot = inplace_vec16_int_at(c, i);
    return slot == (int *)0 ? 0 : *slot;
}

void seq_inplace_vector_insert(void *h, size_t i, int v) {
    inplace_vec16_int *c = (inplace_vec16_int *)h;
    if (c == (inplace_vec16_int *)0 || i > inplace_vec16_int_size(c) ||
        inplace_vec16_int_size(c) >= 16u)
        return;
    inplace_vec16_int_insert_index(c, i, v);
}

void seq_inplace_vector_erase(void *h, size_t i) {
    inplace_vec16_int *c = (inplace_vec16_int *)h;
    if (c == (inplace_vec16_int *)0 || i >= inplace_vec16_int_size(c))
        return;
    inplace_vec16_int_erase_index(c, i);
}

void seq_inplace_vector_fill(void *h, int v) {
    inplace_vec16_int *c = (inplace_vec16_int *)h;
    if (c == (inplace_vec16_int *)0)
        return;
    inplace_vec16_int_assign(c, 16u, v);
}

void seq_inplace_vector_clear(void *h) {
    inplace_vec16_int *c = (inplace_vec16_int *)h;
    if (c == (inplace_vec16_int *)0)
        return;
    inplace_vec16_int_clear(c);
}

/* ---- bit_vector ----------------------------------------------------------- */
void *seq_bit_vector_create(void) {
    bvec *c = (bvec *)seq_ds_take(sizeof(bvec));
    if (c == (bvec *)0)
        return (void *)0;
    *c = bvec_init();
    return (void *)c;
}

void seq_bit_vector_push_back(void *h, int v) {
    bvec_push_back((bvec *)h, v != 0);
}

void seq_bit_vector_pop_back(void *h) {
    bvec_pop_back((bvec *)h);
}

size_t seq_bit_vector_size(void *h) {
    return bvec_size((bvec *)h);
}

int seq_bit_vector_at(void *h, size_t i) {
    bvec *c = (bvec *)h;
    if (i >= c->size)
        return 0;
    return bvec_at(c, i) ? 1 : 0;
}

void seq_bit_vector_set(void *h, size_t i, int v) {
    bvec *c = (bvec *)h;
    if (i < c->size)
        bvec_set(c, i, v != 0);
}

void seq_bit_vector_clear(void *h) {
    bvec_clear((bvec *)h);
}
