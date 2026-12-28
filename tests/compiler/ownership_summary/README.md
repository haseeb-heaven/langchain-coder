# Cross-translation-unit ownership summaries (#376)

`run_suite.py` builds a library translation unit with `c+ -c`, whose
compiler emits an out-of-band ownership summary beside the object:

```
lib.o
lib.o.cplus-summary
```

The summary is versioned, line-oriented, keyed by exported symbol and written
in sorted order so it is stable and diffable:

```
cplus-ownership-summary 1
source lib.cp
fn free_it frees=0 borrows=- takes=- returns=0
fn make_thing frees=- borrows=- takes=- returns=1
fn borrow_thing frees=- borrows=0 takes=- returns=0
fn pass_through_owned frees=- borrows=- takes=0 returns=0
```

Field meanings:

- `frees=<slots>` — pointer parameter slots the function releases (including
  destructor-style functions that release the object handed to them). A
  by-value struct parameter's released pointer field is written as
  `slot.field` (for example `frees=0.p` for
  `void release_box(struct Box b) { free(b.p); }`); the consumer marks that
  field dangling at the call site while leaving sibling fields alone.
- `borrows=<slots>` — pointer parameter slots used without an ownership effect.
- `takes=<slots>` — parameter slots whose ownership leaves the caller (returned
  or stored out of the callee).
- `returns=<0|1>` — the function returns a fresh allocation owned by the caller.

A dependent translation unit consumes the sidecar when the object file is on
its command line (`c+ -fsyntax-only main.cp lib.o`, `c+ main.cp lib.o`), reporting:

| Shape | Diagnostic |
| --- | --- |
| use of a pointer released by a cross-TU callee | `use-after-free: dereference of released pointer` |
| release after a cross-TU release | `double free after call to '...' which frees its argument` |
| allocation returned by a cross-TU allocator never released/transferred | `ownership leaked` |
| use after ownership was transferred across a TU | `use-after-move` |
| second transfer of the same pointer | `ownership of '...' transferred twice` |

External C functions with no source carry the same explicit annotation in a
hand-written sidecar beside their object (see the `external_annotation` cases
in the suite).

## What is established and what is not

DETECTED: the cases above, when the summary was produced by the defining TU or
supplied explicitly, and the effect is straight-line in the summarized body.
This includes a callee that releases a pointer field of a by-value struct
parameter, and indirect releases through both `cb(p)` and `(*cb)(p)` callback
forms.

NOT ESTABLISHED: a missing sidecar is UNKNOWN, never "safe". Effects inside
conditionals, loops or other non-straight-line control flow are omitted from
the summary, and the consumer does not attempt to prove they do not happen.
Arbitrary pointer fields reached through a second-level pointer, function
pointers across TUs, and summaries of libraries without a sidecar are out of
scope. `static` helpers are not exported and therefore not summarized.
