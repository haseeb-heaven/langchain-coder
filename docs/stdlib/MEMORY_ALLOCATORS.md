# C+ memory allocation APIs: `datastack<T>`, `pool<T>`, `arena`

Three explicit allocator facades share the `allocate` / `deallocate` / `reset`
naming used by the C+ standard library. They reuse the existing `stdlib_datastack`,
`stdlib_mem_pool` and `stdlib_arena` implementations; no second allocator engine
is added.

```cpp
#include "stdlib/datastack.hp"
datastack<int> memory;
int* first = memory.allocate(); *first = 10;
int* second = memory.allocate(); *second = 20;
memory.deallocate(second);
memory.deallocate(first);
```

```cpp
#include "stdlib/mempool.hp"
pool<int> memory;
int* first = memory.allocate(); *first = 100;
int* second = memory.allocate(); *second = 200;
memory.deallocate(first);
memory.deallocate(second);
```

```cpp
#include "stdlib/arena.hp"
arena memory;
int* first = (int*)memory.allocate(sizeof(int)); *first = 100;
int* second = (int*)memory.allocate(sizeof(int)); *second = 200;
memory.reset();
```

## Shared contract

| Property | Behaviour |
| --- | --- |
| Element construction | **Raw storage only.** `allocate()` zeroes the returned bytes and never runs a C+ constructor. |
| Element destruction | **Not automatic.** `deallocate()`, `reset()` and the allocator's `drop()` never call `drop()` on a stored object. The caller must destroy resource-owning objects first. |
| Default alignment | 16 bytes for every allocator. `arena::allocate_aligned(bytes, align)` accepts any power-of-two `align`. |
| Allocation failure | Returns `NULL`; no abort, no silent fallback to a heap allocator. |
| Invalid deallocation | `deallocate()` returns `0` on success and `-1` on rejection; rejected calls leave the allocator state unchanged. |
| Thread safety | Instances are not synchronized; use one instance per thread. |
| C ABI | No standard C struct, union or pointer layout changes. The descriptor state lives inside the explicit C+ wrapper object. |

Each returned pointer is a real typed pointer. The C+ compiler lowers
`datastack<T>` / `pool<T>` to one monomorphised class per element type; the
`deallocate` parameter and `allocate` return value have type `T*`.

## `datastack<T>` — LIFO scratch stack

- `T* allocate()` — bumps the stack, returns zero-initialised `T*` or `NULL` on
  exhaustion.
- `int deallocate(T* ptr)` — succeeds only when `ptr` is the **most recent**
  live allocation. Out-of-order, foreign, `NULL` and double deallocations are
  rejected with `-1`.
- `int init(size_t reserve)` — optional, before the first allocation: sets the
  VM reservation size (bytes). The default reserve is 1 MiB.
- `size_t capacity()` / `size_t used()` — diagnostic byte counts.
- `drop()` — releases the VM reservation; called automatically at scope exit.

Backing storage is the existing VM-reserved bump stack (`stdlib_datastack`):
4 bytes of metadata are not added per element; each allocation carries a
fixed 32-byte in-stack header with the previous top and previous allocation so
LIFO rewind is one pointer store.

Lifetime: pointers stay valid until that allocation is deallocated (or the
datastack is dropped). LIFO rewind reuses addresses; after the same address
is handed out again, an old pointer value is indistinguishable from the new
allocation.

## `pool<T>` — fixed-size slot pool

- `T* allocate()` — returns one zero-initialised, 16-byte aligned slot or `NULL`
  when a configured limit or the host allocator refuses.
- `int deallocate(T* ptr)` — validates that `ptr` belongs to a slot of this
  pool and that the slot is currently live. Foreign, misaligned, `NULL`, stale
  and double-freed pointers are rejected with `-1`.
- `int init(size_t max_live)` — optional, before the first allocation: caps the
  number of simultaneously live slots (`0` = unlimited). The default is
  unlimited.
- `size_t live()` — number of currently live slots.
- `drop()` — frees all slabs; called automatically at scope exit.

Rejected pointers never modify allocator state. A released slot is zeroed and
pushed back onto the free list, so the next `allocate()` reuses it. Slabs come
from the existing checked heap (`stdlib_mem_pool`), which is this pool's
original design.

Double-free detection is slot-state based: freeing a slot that is already free
is rejected. Once a freed slot is handed out again, a stale copy of the old
pointer points at the new live allocation and cannot be distinguished without
a generation handle (the lower-level `stdlib_mem_pool` handle API offers that
when required).

## `arena` — bump region with `reset()`

- `void* allocate(size_t bytes)` — returns zero-initialised, 16-byte aligned
  storage in the arena's single block, or `NULL` when the requested size does
  not fit.
- `void* allocate_aligned(size_t bytes, size_t align)` — same, with a
  power-of-two alignment.
- `int init(size_t capacity)` — optional, before the first allocation: sets the
  block capacity in bytes. Default is 64 KiB.
- `void reset()` — O(1) rewind to the start of the block and bumps the arena
  generation. **Every pointer previously returned by this arena is invalidated
  and may be handed out again.**
- `size_t used()` / `size_t capacity()` — diagnostic byte counts.
- `drop()` — releases the arena descriptor; called automatically at scope exit.

Implicit growth is refused: the arena never obtains a second block, so
capacity exhaustion is a deterministic `NULL`. Backing blocks are carved from
the existing compiler-managed VM reservation (`stdlib_arena`).

## Tests

`tests/cases/memory_datastack_api.cp`, `memory_pool_api.cp`,
`memory_arena_api.cp` and `memory_allocators_lifetime.cp` run under
`tests/run_tests.sh` and cover the three target snippets, multiple allocations,
typing, read/write, deallocation, slot reuse, LIFO enforcement, reset,
alignment, capacity exhaustion, invalid pointers, double-free and the raw
construction/destruction contract.
