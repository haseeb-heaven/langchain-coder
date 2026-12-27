/* Modern stdlib API coverage: datastack<T>, pool<T> and arena class facade. */
#include <stdio.h>
#include <stdint.h>
#include "stdlib/datastack.hp"
#include "stdlib/mempool.hp"
#include "stdlib/arena.hp"

int main(void) {
    int failures = 0;

    datastack<int> stack_memory;
    if (stack_memory.init(4096u) != 0) failures++;
    int *sa = stack_memory.allocate();
    int *sb = stack_memory.allocate();
    if (sa == (int*)0 || sb == (int*)0) failures++;
    if (stack_memory.deallocate(sa) != -1) failures++;
    if (stack_memory.deallocate(sb) != 0) failures++;
    if (stack_memory.deallocate(sa) != 0) failures++;
    if (stack_memory.capacity() == 0u || stack_memory.used() != 0u) failures++;

    pool<int> pool_memory;
    if (pool_memory.init(2u) != 0) failures++;
    int *pa = pool_memory.allocate();
    int *pb = pool_memory.allocate();
    if (pa == (int*)0 || pb == (int*)0) failures++;
    if (pool_memory.live() != 2u) failures++;
    if (pool_memory.deallocate(pa) != 0) failures++;
    if (pool_memory.deallocate(pa) != -1) failures++;
    if (pool_memory.allocate() != pa) failures++;
    if (pool_memory.deallocate(pb) != 0) failures++;
    if (pool_memory.deallocate(pa) != 0) failures++;
    if (pool_memory.live() != 0u) failures++;

    arena arena_memory;
    if (arena_memory.init(256u) != 0) failures++;
    int *aa = (int*)arena_memory.allocate(sizeof(int));
    int *ab = (int*)arena_memory.allocate_aligned(sizeof(int), 32u);
    if (aa == (int*)0 || ab == (int*)0) failures++;
    if (((uintptr_t)ab & 31u) != 0u) failures++;
    if (arena_memory.used() == 0u || arena_memory.capacity() != 256u) failures++;
    arena_memory.reset();
    if (arena_memory.used() != 0u) failures++;
    if (arena_memory.allocate(512u) != (void*)0) failures++;

    printf("MEMORY_ALLOCATORS_API failures=%d\n", failures);
    return failures == 0 ? 0 : 1;
}
