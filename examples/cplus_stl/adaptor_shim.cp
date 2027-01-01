/* One-time C ABI shim (allocator + handle construction) for the C+
 * adaptor-container extension.  Compiled once with --legacy-c.  CTL keeps
 * its plain-C allocator calls and C layout; malloc/calloc/realloc are routed
 * to the thread-local DataStack and free is a no-op, so one scope rewind
 * reclaims everything.  Policy tags select the DataStack region used:
 * plain bump, recorded scope mark, chained arena blocks, or one fixed
 * stack block (growth refused when it fills).
 */
#include "cplus/cplus.h"
#include "stdlib/datastack.hp"
#include "stdlib/stl_adaptors_abi.h"
#include "adaptor_shim_internal.h"

__thread stdlib_datastack stdlib_tls_datastack;
__thread adapt_ctx *adapt_active;

adapt_ctx *adapt_enter(adaptor_handle *handle) {
    adapt_ctx *previous = adapt_active;
    adapt_active = &handle->ctx;
    return previous;
}

void adapt_leave(adapt_ctx *previous) {
    adapt_active = previous;
}

void *adapt_take(size_t bytes) {
    adapt_ctx *c = adapt_active;
    error allocation_error = error();
    unsigned char *raw;
    size_t want, total, requested;
    int spill = 0;
    if (c == (adapt_ctx *)0 || bytes == 0 || bytes > (size_t)-1 - ADAPT_PREFIX)
        return (void *)0;
    want = (bytes + ADAPT_PREFIX - 1u) & ~(ADAPT_PREFIX - 1u);
    total = want + ADAPT_PREFIX;
    if (c->policy == CPLUS_STL_POLICY_STACK || c->policy == CPLUS_STL_POLICY_ARENA) {
        if (c->block == (unsigned char *)0 || total > c->cap - c->used) {
            if (c->policy == CPLUS_STL_POLICY_STACK) {
                /* CTL cannot survive a NULL from realloc: mark the fixed
                 * region full and spill to the enclosing DataStack bump. */
                c->exhausted = 1;
                spill = 1;
            } else {
                size_t block_size;
                block_size = total < ADAPT_BLOCK ? ADAPT_BLOCK
                                                 : (total + ADAPT_BLOCK - 1u) & ~(ADAPT_BLOCK - 1u);
                c->block = (unsigned char *)stdlib_datastack_alloc(c->ds, block_size, 16u,
                                                                   &allocation_error);
                if (c->block == (unsigned char *)0)
                    return (void *)0;
                c->cap = block_size;
                c->used = 0;
            }
        }
        if (!spill) {
            raw = c->block + c->used;
            c->used += total;
            memset(raw, 0, total);
            requested = bytes;
            memcpy(raw, &requested, sizeof(requested));
            return raw + ADAPT_PREFIX;
        }
    }
    raw = (unsigned char *)stdlib_datastack_alloc(c->ds, total, 16u, &allocation_error);
    if (raw == (unsigned char *)0)
        return (void *)0;
    requested = bytes;
    memcpy(raw, &requested, sizeof(requested));
    return raw + ADAPT_PREFIX;
}

void *adapt_malloc(size_t bytes) {
    return adapt_take(bytes);
}

void *adapt_calloc(size_t count, size_t size) {
    if (size != 0 && count > (size_t)-1 / size)
        return (void *)0;
    return adapt_take(count * size);
}

void *adapt_realloc(void *old_pointer, size_t bytes) {
    size_t requested;
    void *fresh;
    if (old_pointer == (void *)0)
        return adapt_take(bytes);
    memcpy(&requested, (const unsigned char *)old_pointer - ADAPT_PREFIX, sizeof(requested));
    fresh = adapt_take(bytes);
    if (fresh == (void *)0)
        return (void *)0;
    memcpy(fresh, old_pointer, requested < bytes ? requested : bytes);
    return fresh;
}

/* CTL frees one block at a time; a no-op keeps every byte alive until one
 * DataStack scope rewind reclaims the whole container. */
void free(void *pointer) {
    (void)pointer;
}

static int adapt_int_less(int *left, int *right) {
    return *left < *right;
}

static adaptor_handle *adapt_handle_create(int policy, size_t capacity, int kind) {
    error allocation_error = error();
    stdlib_datastack *ds = stdlib_thread_datastack(&allocation_error);
    adaptor_handle *handle;
    if (ds == (stdlib_datastack *)0)
        return (adaptor_handle *)0;
    handle = (adaptor_handle *)stdlib_datastack_alloc(ds, sizeof(*handle), 16u, &allocation_error);
    if (handle == (adaptor_handle *)0)
        return (adaptor_handle *)0;
    memset(handle, 0, sizeof(*handle));
    handle->kind = kind;
    handle->policy = policy;
    handle->ctx.policy = policy;
    handle->ctx.ds = ds;
    handle->mark = stdlib_scratch_enter(ds);
    if (policy == CPLUS_STL_POLICY_STACK) {
        size_t cap = capacity != 0 ? capacity : (size_t)8192;
        handle->ctx.block =
            (unsigned char *)stdlib_datastack_alloc(ds, cap, 16u, &allocation_error);
        if (handle->ctx.block == (unsigned char *)0)
            return (adaptor_handle *)0;
        handle->ctx.cap = cap;
    }
    return handle;
}

void *stl_adaptor_stack_create(int policy, size_t capacity) {
    adaptor_handle *handle = adapt_handle_create(policy, capacity, 0);
    stack_int *container;
    adapt_ctx *previous;
    if (handle == (adaptor_handle *)0)
        return (void *)0;
    previous = adapt_enter(handle);
    container = (stack_int *)adapt_take(sizeof(stack_int));
    if (container != (stack_int *)0) {
        *container = stack_int_init();
        handle->container = container;
    }
    adapt_leave(previous);
    return handle;
}

void *stl_adaptor_queue_create(int policy, size_t capacity) {
    adaptor_handle *handle = adapt_handle_create(policy, capacity, 1);
    queue_int *container;
    adapt_ctx *previous;
    if (handle == (adaptor_handle *)0)
        return (void *)0;
    previous = adapt_enter(handle);
    container = (queue_int *)adapt_take(sizeof(queue_int));
    if (container != (queue_int *)0) {
        *container = queue_int_init();
        handle->container = container;
    }
    adapt_leave(previous);
    return handle;
}

void *stl_adaptor_pqueue_create(int policy, size_t capacity) {
    adaptor_handle *handle = adapt_handle_create(policy, capacity, 2);
    pqu_int *container;
    adapt_ctx *previous;
    if (handle == (adaptor_handle *)0)
        return (void *)0;
    previous = adapt_enter(handle);
    container = (pqu_int *)adapt_take(sizeof(pqu_int));
    if (container != (pqu_int *)0) {
        *container = pqu_int_init(adapt_int_less);
        handle->container = container;
    }
    adapt_leave(previous);
    return handle;
}

void *stl_adaptor_hive_create(int policy, size_t capacity) {
    adaptor_handle *handle = adapt_handle_create(policy, capacity, 3);
    hive_int *container;
    adapt_ctx *previous;
    if (handle == (adaptor_handle *)0)
        return (void *)0;
    previous = adapt_enter(handle);
    container = (hive_int *)adapt_take(sizeof(hive_int));
    if (container != (hive_int *)0) {
        *container = hive_int_init();
        handle->container = container;
    }
    adapt_leave(previous);
    return handle;
}
