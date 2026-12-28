# Pointer aliasing and provenance (#377)

`run_suite.py` exercises the flow-sensitive provenance pass
(`compiler/Analysis/ProvenanceAnalysis.cpp`) over separately compiled C
programs. No C pointer representation or ABI is changed: the pass is static.

## Provenance model

Every pointer carries an origin object: heap allocation site, parameter,
stack object, global, or UNKNOWN (external function result / integer with no
tracked pointer provenance). Aliases share the origin. Tracked through
assignments, casts, arguments, returns, pointer arithmetic, member/array
access and integer round-trips (`(uintptr_t)p` → `(T *)u`).

## Cases and diagnostics

| Case | Expected |
| --- | --- |
| alias invalidated by release | `[CPLUS-PROVENANCE] stale pointer` |
| integer round-trip then release | `stale pointer` |
| write through stale alias | `stale pointer` |
| double release through alias | `double release` |
| overwrite owned pointer without release | `invalid reassignment` |
| release of stack address | `release of non-heap pointer` |
| returning address of local | `local-address escape` |
| double release through `&free` function pointer | `double release` |
| branch/loop integer round-trip UAF | `stale pointer` |
| stale use through pointer-to-pointer alias | `stale pointer` |
| struct value copy aliases a released field (#883) | `stale pointer` |
| double release through a struct value copy (#883) | `double release` |
| external function result | `provenance UNKNOWN` Note |
| `&cplus_release` with unknown provenance | STRICT rejects; DEFAULT note; LEGACY disabled |

Safe cases cover a valid integer round-trip, release-then-reassign, pointer
arithmetic aliasing, pointer-to-pointer release, checked-realloc failure
branches with compound conditions, struct-copy aliases used on either side
before the single release, and all build and execute.

## Limits

DETECTED: the table above, for straight-line flow and the tracked forms.
Control-flow joins keep a root that may have been released on either live
branch; paths terminated by `return`, `break`, `continue` or a `noreturn`
call do not contribute to the join.
Pointer fields inside local structs/unions are keyed by declaration and member
path, and a struct/union value copy (`struct S b = a;`, `b = a;`, including
nested member copies) aliases those fields to the same provenance root, so a
release through either copy invalidates the other (#883). Fields reached
through pointers (`sp->p`), array elements (`a[i].p`), designated init-list
copies and values passed by value across a call remain untracked and are
reported as UNKNOWN where applicable; arbitrary function-pointer returns are
UNKNOWN except via the existing alias machinery. UNKNOWN provenance is
reported as a Note and is never assumed safe. Struct-copy aliasing diagnostics
follow the same severity as direct same-TU provenance errors in both DEFAULT
and STRICT.
