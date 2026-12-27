# Data-race and lock-discipline model

Non-normative companion to
[the language specification](../cplus-0.3-spec.md) §6 and §17. It records what
C+ enforces today about concurrency, the model the current heuristics
approximate, and what a checker that enforced the model would need.

## 1. What is enforced today

| Rule | Diagnostic | Observed |
| --- | --- | --- |
| A thread entry function writes a shared global directly or through same-TU callees (multiple levels, recursion guarded) | `[CPLUS-FFI] unsynchronized write to shared global '<g>' in thread function '<f>'` / `[CPLUS-RACE] DETECTED unsynchronized write to shared location '<loc>'` | rejected (default warning policy; STRICT error) |
| Aliased access through `&global`, `&global.member`, `&array[i]`, casts, pointer copies, pointer-to-pointer, global pointer initializers, aggregate pointer members or a thread argument carrying `&global` | `[CPLUS-RACE] DETECTED ... shared location '<underlying location>'` | rejected (warning by default, error in STRICT) |
| A thread entry calls a libc external with shared static storage or shared global state (`localtime`, `gmtime`, `asctime`, `ctime`, `strtok`, `strerror`, `getenv`, `rand`, `srand`, `random`, `srandom`) | `[CPLUS-RACE] DETECTED call to '<f>' ... accesses shared static storage '<loc>' ...` | warned by default, rejected in STRICT |
| A thread entry calls an unclassified external, or the host calls one while a thread is live | `[CPLUS-RACE] ... has no body in this translation unit and no classified thread-safety effect; STRICT cannot establish data-race freedom` | DEFAULT `NOT ESTABLISHED` note; rejected in STRICT |
| An indirect call (function pointer) in a thread entry or in the host while a thread is live | `[CPLUS-RACE] indirect call ... has no resolvable direct callee; STRICT cannot establish data-race freedom` | DEFAULT `NOT ESTABLISHED` note; rejected in STRICT |
| A thread entry cannot be resolved, or has no body in this TU | `[CPLUS-RACE] ... cannot resolve thread entry` / `thread entry '<f>' has no body ...` | DEFAULT `NOT ESTABLISHED` note; rejected in STRICT |
| The same object is passed to two `pthread_create` calls | `[CPLUS-BORROW] unsynchronized shared state passed to multiple threads: '<p>'` | rejected (STRICT) |
| A stack object is passed to a thread | `[CPLUS-BORROW] stack borrow passed to thread: '<p>'` | rejected (STRICT) |
| Unlock without a matching lock in the same function | `mutex '<m>' is unlocked without a matching lock in this function` | warned (fatal by default) |
| Two functions acquire the same pair of mutexes in opposite order | `inconsistent lock order: '<a>' and '<b>' are acquired in opposite orders by different functions; potential deadlock` | warned (fatal by default) |
| A resource released and then used, moved or aliased across a call | `CPLUS-OWNER` / `CPLUS-LIFETIME` rules (ownership model) | rejected |

Direct unsynchronized writes to a shared global in a thread entry function are
detected, and the pass follows same-TU callee chains (up to its recursion/
depth guard), binding pointer parameters to the shared location passed at the
call site. Locksets carry through those helpers, and `pthread_mutex_trylock` /
`mtx_trylock` only mark the lock held in the success branch of the surrounding
condition; condition-variable wait/signal are accepted under the mutex that
protects the shared accesses.

### External function classification

Externals have an explicit thread-safety class instead of a flat allowlist:

| Class | Examples | Effect |
| --- | --- | --- |
| stateless / caller-owned | `memcpy`, `strlen`, `atoi`, `sqrt`, `time`, `clock_gettime`, `strftime`, `localtime_r`, `gmtime_r`, `strtok_r`, `strerror_r`, `rand_r` | accepted in DEFAULT and STRICT |
| internally synchronized | `printf`, `fopen`/`fread`/`fwrite`, `malloc`/`calloc`/`realloc`/`free` | accepted (implementation-provided locks) |
| synchronization primitive | `pthread_create`/`join`, `pthread_mutex_*`, `pthread_cond_*`, `thrd_*`, `mtx_*` | handled by the lockset/thread analysis |
| terminating | `abort`, `exit`, `quick_exit`, `_Exit`, `__assert_fail` | accepted |
| shared static storage | `localtime`, `gmtime`, `asctime`, `ctime` (`libc.shared_tm`); `strtok` (`libc.strtok_state`); `strerror` (`libc.strerror_buffer`); `getenv` (`libc.environment`) | shared access event; returned storage is tracked as that shared location |
| shared global state | `rand`, `srand`, `random`, `srandom` (`libc.prng_state`) | shared access event |
| C+ runtime helper | `cplus_*`, `__cplus_*` | treated as runtime-provided |
| unknown | anything else without a body in this TU | DEFAULT `NOT ESTABLISHED`; STRICT rejects |

These are heuristics over syntax, aliases and explicit libc contracts, not a
happens-before analysis. Locksets are local to one thread entry. Object identity
through arbitrary pointer arithmetic, opaque callbacks and library-internal
state not listed above keeps `[CPLUS-RACE] NOT ESTABLISHED` and is not claimed
as race-free. Direct global-pointer dereferences (`g->field++`) are handled by
the AST race pass in DEFAULT (warning) and STRICT (error).

## 2. The model

- **Memory location** — an object identified by address: a global, a stack
  object, a heap block or one of its fields.
- **Access event** — one read or write of a location by one thread.
- **Happens-before** — the partial order C11 defines: thread start/join,
  mutex lock/unlock, condition-variable handoff, atomic release/acquire on the
  same atomic object.
- **Data race** — two access events to the same location, by different threads,
  at least one a write, not ordered by happens-before (the C11 definition).
- **Lock discipline** — for every mutex, an unlock has a matching prior lock on
  the same thread, and all functions acquire mutexes in one global order.

The two rules the model states:

- **R-1 (no data races).** No two conflicting access events to one location may
  be unordered by happens-before.
- **R-2 (lock discipline).** Locks are matched, released on every path, and
  acquired in a consistent order.

## 3. What a checker would need

For R-1 (a race detector in the compiler, not a runtime tool):

1. **Memory locations and aliasing.** Two pointers must be provably distinct or
   approximable to the same object: this reuses the alias classes from the
   borrow model and needs field sensitivity for structs and arrays.
2. **Thread identification.** `pthread_create` / `thrd_create` entry points,
   including entry through a wrapper or a function pointer; the current rule
   only recognises the literal entry function and argument shapes.
3. **Escape and sharing facts.** Which heap blocks and globals can be reached
   by more than one thread: by pointer argument (recognised today), by a global
   pointer (the reproducer above), through a struct field, or by capture.
4. **A happens-before model.** Either a lockset analysis (which locks are held
   at each access; conservative but local) or vector clocks (precise, needs
   summaries). Today there is no lock state carried across calls — `heldLocks_`
   is per function.
5. **Synchronisation contracts.** `pthread_mutex_lock/unlock`,
   `pthread_cond_wait`, `thrd_*` and C11 atomics need effect summaries: what
   they order and what they read/write. The concurrency pass models mutex
   locksets, try-lock success branches and atomic access classes; condition
   variables are accepted through the surrounding mutex lockset rather than a
   full handoff happens-before relation.
6. **Interprocedural summaries.** A thread entry called from another TU, or a
   lock taken in a callee, has to reach the call site; sibling inputs can be
   summarized the way cross-TU free effects now are, libraries cannot.

For R-2 the checker additionally needs the per-function lock state to be
composed across calls (lock taken in `f`, released in `g`) and every path
through the function to be checked for balanced release.

## 4. Does the model need a language or ABI change?

- **No ABI change.** Threads, mutexes and atomics are ordinary C objects and
  functions; the rules are about how they are used.
- **No new syntax for R-1/R-2 as stated.** The facts come from existing C
  constructs (`pthread_*`, `<threads.h>`, `<stdatomic.h>`); atomics are already
  available through the host header.
- **A checker that only accepts what it can verify would need a way to state
  intent.** An unknown external function that is in fact thread-safe, or a
  function-pointer entry, cannot be proven from its body. As with the borrow
  model, that needs a contract (the existing JSON contracts) or an annotation —
  an annotation would be a new language feature and is not part of this model.

## 5. Suggested order if this is implemented

1. extend the sharing rule to objects reachable through a global pointer (the
   reproducer above), reusing the alias classes;
2. summarize sibling thread entry and lock effects;
3. carry lock state across single-level calls so R-2 is checked on both sides;
4. only then a lockset analysis for R-1, which needs the facts above first.

## 6. Relationship to the runtime

A runtime detector (TSan) exists in the toolchain matrix but is not a C+
guarantee: on this host the driver probe rejects `--sanitize=thread`
(`docs/LIMITATIONS.md` §2), and TSan runs only in CI. Nothing in this model
claims a runtime check.
