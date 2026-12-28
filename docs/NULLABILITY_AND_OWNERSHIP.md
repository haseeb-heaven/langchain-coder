# Nullable pointers and ownership in C+

This page documents the pointer nullability rule (`[CPLUS-NONNULL]`) and the
ownership model as implemented by C+ 0.3.3, with tested examples for building
linked structures without unsafe escape hatches. The normative requirements are
§8 (NULL-1 … NULL-6) and §6 (OWN-1 … OWN-10) of
[spec/cplus-0.3-spec.md](spec/cplus-0.3-spec.md); the regression cases live in
[../tests/investigation/cases/](../tests/investigation/cases/).

All examples below were compiled with the `c+` built from `develop` at
`fbeda2a85aa1` and, where marked, run through the WebAssembly API handler.

## 1. Nullable pointer syntax

A raw pointer in a `.cp` or `.hp` translation unit is **non-nullable by
declaration**. The compiler's `[CPLUS-NONNULL]` check rejects an *exact null
constant* – `NULL`, `nullptr`, integer literal `0`, a cast of one such as
`(Node *)0`, a parenthesized `(0)`, a suffixed literal such as `0U`, or an
object-like macro defined in the translation unit whose expansion is one of
these – when it is:

- assigned to a pointer binding (including its initializer),
- returned from a function whose return type is a pointer, or
- passed to a function parameter whose type is a pointer.

For pointer members of `struct`/`union` initializers, enforcement is opt-in:
a member annotated `cplus_nonnull` (also defined as an empty macro in
`<cplus/cplus.h>`) rejects a null constant, `{0}`/`{}`, or an omitted top-level
initializer in a brace or designated struct initializer, while unannotated
members retain plain-C aggregate initialization compatibility (for example
`struct node a = { 1, 0 };`). Union initializers initialize only the active
member, so omitted union members are not reported.

Mark a pointer nullable with `CPLUS_NULLABLE` (or the lowercase
`cplus_nullable`) by including `<cplus/cplus.h>`, where the mark is defined as an
empty macro:

```c
#include <cplus/cplus.h>

CPLUS_NULLABLE Node *root = NULL;      /* before the declarator */
Node *CPLUS_NULLABLE root2 = NULL;     /* after the star: also accepted */

static CPLUS_NULLABLE Node *find(Node *head, int key);   /* nullable return */
static void visit(CPLUS_NULLABLE Node *p);               /* nullable parameter */
```

`CPLUS_NULLABLE` placed on a pointer parameter or return type documents that
`NULL` is a legal value. It is **required** if the function returns `NULL` on
some path; a plain `Node *find(...)` that returns `NULL` is rejected with
`[CPLUS-NONNULL] null constant returned from non-nullable pointer function
'find'`.

### What is checked and what is not

| Construct | `[CPLUS-NONNULL]` result |
| --- | --- |
| `int *p = NULL;` / `p = 0;` / `p = (int *)0;` / `p = 0U;` | rejected (`null constant assigned to non-nullable pointer 'p'`) |
| `return NULL;` from an unmarked pointer-returning function | rejected (`null constant returned from non-nullable pointer function '…'`) |
| `takes(NULL);` where `takes(int *p)` | rejected (`null constant passed to non-nullable pointer parameter 'p'`) |
| pointer typedefs (`typedef Node *NodePtr;`) and function-pointer typedefs | rejected when used as a non-nullable pointer |
| `if (p == NULL)` / `if (p != 0)` | accepted (comparisons are not assignments) |
| `node->next = NULL;` on a field declared in a struct | accepted (member writes are outside the check); annotate the field for readability |
| `CPLUS_NULLABLE` before the type or after the star | accepted |
| `nullptr` (`int *p = nullptr;`) in a direct declaration, assignment, return, or argument | rejected like `NULL`/`0`; mark the pointer `CPLUS_NULLABLE` to allow it |
| `nullptr` in a `cplus_nonnull` pointer member of a brace/designated aggregate initializer, e.g. `Node n = { 1, nullptr };` or `{ .ptr = nullptr }` | rejected (same null-constant rule as direct assignments) |
| brace/designated initializer `Node n = { 1, NULL };`, nested or array-of-aggregate initializers, universal `{0}`/`{}`, and omitted top-level `cplus_nonnull` members | rejected when a `cplus_nonnull` pointer member receives a null or implicit-zero value; unannotated and nullable members, union active-member initializers, and uninitialized whole objects keep plain-C compatibility |
| `#define NOTHING NULL` then `int *p = NOTHING;` (object-like macros defined in the translation unit) | rejected (null-valued macros are resolved by the check) |
| function-like macro `#define NIL() (0)` then `int *p = NIL();` | accepted (open false negative: function-like macros are not expanded) |
| `int *p = (0);` / `(void *)(0)` | rejected (parenthesized and cast-wrapped null constants are recognized) |
| nested designated initializer `Outer o = { .in.p = &v }` leaving a sibling `cplus_nonnull` member of `Inner` uninitialized | accepted (open false negative: nested designated paths are not tracked for omitted siblings) |

The check is a token-level declaration scan, not a type system and not
flow-sensitive: it does not prove a pointer non-null after a guard, and a value
obtained from a call, a parameter or arithmetic is not tracked (NULL-2, NULL-6).
Only `.cp`/`.hp` files are checked; the same source in a `.c` file is treated as
plain C (NULL-5).

## 2. Ownership semantics

C+ 0.3.3 tracks three kinds of value (OWN-1):

1. **Resource values** – `resource struct T { … };` (or a `class` with a
   destructor, `void drop(void)`). A live resource value in automatic storage is
   destroyed exactly once at scope exit (including `return`, `break`/`continue`
   leaving the scope, and each loop iteration). The destructor convention is
   `void T_drop(T *self)` or the class method `drop`. Resource values cannot be
   copied implicitly; ownership is transferred explicitly with `cplus_move(x)`,
   which leaves the source moved-from (OWN-2…OWN-4).
2. **Managed allocations** – `managed T *p = cplus_new(T);`,
   `cplus_new_array(T, n)`, `cplus_alloc`, `cplus_zalloc`. The binding owns the
   allocation and it is released automatically at scope exit; `p.len` is the
   element count. A double release is `[CPLUS-OWNER] double free of '…'`, and a
   use after release is `[CPLUS-LIFETIME] … use-after-free: dereference of
   released pointer '…'` (OWN-5, OWN-6).
3. **Borrows** – taking the address of a tracked value or passing it to a
   function creates a borrow for that access. Using the borrow after the owner
   was destroyed is rejected. There is no explicit borrow operator and no
   Rust-style borrow checker: no lexical lifetimes, no alias exclusivity, and no
   temporal guarantee for raw pointers C+ did not allocate (OWN-8, OWN-9, OWN-10).

`p = realloc(p, …)` – reallocating into the binding that is its own source – is
rejected with `[CPLUS-REALLOC]` because a failed reallocation would lose the
original block (OWN-7). Assign the result to a second pointer and check it:

```c
int *grown = (int *)realloc(buf, 8 * sizeof(int));
if (grown == NULL) { free(buf); return 1; }
buf = grown;
```

Plain `malloc`/`free` pointers outside the three tracked forms are ordinary C:
they carry no automatic cleanup, and the compiler's temporal diagnostics cover
only the obvious same-translation-unit cases (NIM-2). The #407 audit
(`tests/compiler/ownership_lifetime/`) adds two fail-closed rules: an address of
a frame-local stored through an out-parameter's member (`out->f = &local`,
`arr[i].f = &local`) is rejected like `*out = &local`, and `--strict` rejects a
`cplus_release` of a pointer whose provenance is unknown (plain C `free` keeps
the advisory note for C-interop buffers). A stale cross-TU handle after
allocator address reuse remains undetected in DEFAULT mode; STRICT fails closed.

The round-2 audit (`tests/compiler/ownership_lifetime/`, 62 cases) extends
those rules: out-parameter escapes through a local alias of the out-parameter,
a cast, a conditional arm, a decayed local array, `&local.field`, a local
pointer copy, or a copied local struct are rejected in both modes. Using or
releasing the pre-`realloc` pointer is rejected outside the branch where the
realloc result was proven NULL (the documented checked-realloc failure path
remains accepted). STRICT also fails closed when a pointer of unknown
provenance reaches `cplus_release` through a local function-pointer variable
or a same-TU helper that releases its argument. Still not detected: an address
laundered through a local array element (`slot[0] = &local; *out = slot[0]`),
a static loop-carried double release (the runtime double-free guard traps it
at exit 104), and general read/write borrow overlap (`fill(p, p)`), which is
accepted because rejecting it would reject valid C. The safe/unsafe boundary
is the C ABI itself: calling an ordinary C function is allowed without a trust
annotation (FFI-1) and `--legacy-c` disables every C+ analysis, so it is
documented as **NOT safe** (FFI-5).

## 3. Linked lists, BSTs and AVL trees

These structures are fully expressible in checked C+ with **no unsafe
operations and no `--legacy-c` fallback**. The node storage is allocated with
ordinary `malloc`/`free`, so the nodes are manually owned; the C+ value is that
the null handling and the obvious lifetime errors are checked. The pattern is:

- return `CPLUS_NULLABLE Node *` from every constructor/search/insert that can
  yield an empty link, and return `NULL` on allocation failure;
- declare the root local and every nullable parameter `CPLUS_NULLABLE`;
- keep non-nullable parameters for functions with a non-null precondition (for
  example `void print_node(Node *n)` called only after a NULL check);
- null-check before every dereference; free with an explicit recursive or
  iterative traversal.

A minimal checked linked list:

```c
#include <stdio.h>
#include <stdlib.h>
#include <cplus/cplus.h>

typedef struct Node Node;
struct Node {
  int value;
  CPLUS_NULLABLE Node *next;
};

static CPLUS_NULLABLE Node *node_new(int value) {
  Node *n = (Node *)malloc(sizeof(Node));
  if (n == NULL) return NULL;
  n->value = value;
  n->next = NULL;
  return n;
}

static CPLUS_NULLABLE Node *list_push(CPLUS_NULLABLE Node *head, int value) {
  CPLUS_NULLABLE Node *node = node_new(value);
  if (node == NULL) return head;
  node->next = head;
  return node;
}

static void list_free(CPLUS_NULLABLE Node *head) {
  while (head != NULL) {
    CPLUS_NULLABLE Node *next = head->next;
    free(head);
    head = next;
  }
}
```

The same pattern for a binary search tree and an AVL tree is in
`tests/investigation/cases/findings/{linked_list_ok,bst_ok,avl_ok}.cp`; all
three compile, pass `c+ -fsyntax-only --default` and `c+ -fsyntax-only --strict`, run natively
and through the WebAssembly API, and produce the expected output. The
unannotated versions (`*_nonnull_reject.cp`) show exactly which declarations
`[CPLUS-NONNULL]` rejects.

## 4. When `[CPLUS-NONNULL]` looks like a false positive

For a new linked-structure implementation the diagnostic is a declaration
requirement rather than a flow-sensitive proof. The usual causes of a reported
error are:

- forgetting the mark on the head/root local after initialising it to `NULL`;
- returning `NULL` from `node_new`/`find` without marking the return type
  `CPLUS_NULLABLE`;
- passing `NULL` to a helper parameter declared without the mark.

Known **false negatives** are listed in the table in §1 (header-defined and
function-like macros, nested designated initializer siblings, and
uninitialized whole objects). Known **false positives** in the safe-mode analysis
outside this check include guarded arithmetic: `b == 0 ? a : gcd(b, a % b)` is
reported as `[CPLUS-ARITH] remainder by zero cannot be excluded` even though the
guard precedes the remainder, and strict mode rejects the `memset` macro
expansion in `heap_bounded.cp` with `[CPLUS-FFI] arithmetic in a macro expansion
cannot be instrumented`. These are recorded as findings in
`tests/investigation/findings.json` rather than worked around by weakening the
compiler.

## 5. Reproducing the evidence

```sh
cmake -S . -B build -DCMAKE_PREFIX_PATH=/opt/homebrew/opt/llvm   # macOS; CI uses its own LLVM
cmake --build build --target c+ --parallel 1
python3 tests/investigation/run_investigation.py                # writes tests/investigation/report.json
sh tests/investigation/run_tests.sh                             # fast native regression gate
```

The full report records the compiler git SHA, each case's expected behaviour,
the status (`PASS`/`FAIL`/`UNSUPPORTED`/`UNKNOWN`/`INFRA_ERROR`) on four
backends – the WebAssembly API handler, `c+ -fsyntax-only --default`, the local `c+`/run CLI and the strict verification pipeline – and the production probe
against `https://cplus-api.vercel.app` in `production_probe.json`.
