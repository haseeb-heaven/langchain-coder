# Concurrency and data-race detection (#378)

Static analysis implemented in `compiler/Analysis/ConcurrencyAnalysis.cpp`,
following `docs/spec/models/data-races.md`. It is compile-time only; no C ABI
or library change.

## What is DETECTED

- Unsynchronised write/read to a shared global or global-reachable field
  (`g`, `g->value`, `g[]`) from a thread entry function (`pthread_create` /
  `thrd_create`), including nested same-TU helpers, recursion (guarded) and
  pointer parameters bound to the location passed at the call site.
- Aliases through `&global`, `&global.member`, `&array[i]`, casts, pointer
  copies, pointer-to-pointer, file-scope pointer initializers, aggregate
  pointer members and `pthread_create` arguments carrying `&global`.
- Calls to libc externals with shared static storage or hidden global state
  (`localtime`, `gmtime`, `asctime`, `ctime`, `strtok`, `strerror`, `getenv`,
  `rand`, `srand`, `random`, `srandom`), including access through their
  returned storage; DEFAULT warns and STRICT rejects.
- Inconsistent mutex protection: two thread functions protect the same shared
  location with disjoint mutex sets.
- Access to a location outside its annotated protected region (optional
  `CPLUS_THREAD_SAFETY_PATH` JSON: `{"version":1,"guarded_by":{"g":"m"}}`).
- A call to a function with a missing required lock (annotation
  `requires_lock`).
- Shared location accessed both atomically and non-atomically across threads.
- Invalid atomic memory order (load with release, store with acquire,
  unknown order constant).

Locks acquired in a helper function remain held for the caller (same-TU
interprocedural lockset); `pthread_mutex_trylock`/`mtx_trylock` count as held
only on the success branch of the surrounding condition. Mutex balance and
lock-order inversion are checked by the existing safety pass and are not
duplicated here.

## What fails closed

- Unclassified external calls from a thread entry, or from the host while a
  thread is live: rejected in STRICT, `NOT ESTABLISHED` note in DEFAULT.
- Indirect calls (function pointers) in a thread entry or live host: rejected
  in STRICT, `NOT ESTABLISHED` note in DEFAULT.
- Unresolved thread entries and entries with no body in this TU: rejected in
  STRICT with a `NOT ESTABLISHED` diagnostic, note in DEFAULT.

## What is NOT ESTABLISHED

- Missing diagnostics never mean "race free": the pass emits an explicit
  `NOT ESTABLISHED` note per analysed thread function, and for a thread entry
  with no body in this TU.
- Locksets are local to one thread entry and do not model a full happens-before
  relation; condition-variable handoff is accepted through the mutex lockset
  rather than a signal/wait ordering proof.
- Objects shared only through a parameter when its origin cannot be resolved
  from syntax, opaque callback targets and arbitrary pointer arithmetic are out
  of scope for this pass.
- ThreadSanitizer: validated on this host (macOS arm64) by building the racy
  program with `--legacy-c --sanitize=thread` (a Safe/STRICT build rejects the
  program statically first) and running it: TSan reported the data race and
  aborted (rc -6, `SUMMARY: ThreadSanitizer: data race`). If the probe cannot
  build or run, the suite records `UNSUPPORTED`, never PASS.
