# C+ standard library API conventions

This page records the public API rules for every header under `stdlib/`.
It is the normative reference for new code and for the migration in
[CPLUS_API_MIGRATION.md](CPLUS_API_MIGRATION.md); the naming inventory and
findings are in [CPLUS_NAMING_AUDIT.md](CPLUS_NAMING_AUDIT.md).

## 1. Type names

- Public C+ classes use UpperCamelCase: `Error`, `File`, `Directory`, `Path`,
  `Vec2d`, `ColorRGB`, `BitSet64`.
- The error class was renamed from `error` to `Error`: C+ constructor-call and
  method-call lowering resolves the exact class identifier, so a macro or
  typedef alias cannot provide a second usable spelling. For C callers,
  `typedef Error error;` remains in `stdlib/error.hp` for declarations.
- Other historical lowercase classes (`string`, `string_view`, `connection`,
  `listener`, `http_client`, `json`, ...) keep their lowercase class name for
  now, because the lowered C struct tags, generated method symbols, and a
  large body of existing call sites depend on it; a macro/typedef alias does
  not work for constructor or method calls. Renaming them is tracked in
  [CPLUS_NAMING_AUDIT.md](CPLUS_NAMING_AUDIT.md) and requires either a
  compiler-side class alias or a coordinated migration.
- New classes never use a `cplus_` prefix. A `cplus_`-prefixed name is only
  acceptable for internal implementation detail that users never type (for
  example, helpers invoked by generated code).
## 2. Spelling of names

Do not abbreviate public names. Use complete words:

| Avoid | Use |
|---|---|
| `err` | `status` (an out-parameter) or `error` (a value) |
| `buf` | `buffer` |
| `len` | `length` |
| `ptr` | `pointer` |
| `ctx` | `context` |
| `src`, `dst` | `source`, `destination` |
| `tmp` | `temporary` |
| `dir`, `fs` | `directory`, `filesystem` |
| `f`, `fp` | `file`, `stream` |
| `argc`, `argv` | `argument_count`, `arguments` |

Established C ABI symbols (`malloc`, `free`, `strlen`, `memcpy`, ...) are never
renamed. Parameter names are not part of the C ABI, so renaming a parameter
never breaks binary compatibility.

## 3. Error handling

- Construction: `Error error = Error();` — a freshly constructed `Error` is
  successful (`success() == 1`, `has_error() == 0`, `code() == CPLUS_EXIT_OK`,
  `category() == STDLIB_CATEGORY_OK`, `message()` is `""`).
- Queries: `success()`, `has_error()`, `code()`, `category()`, `message()`.
- Mutation: `set(code, message)`, `set_category(category, code, message)`,
  `clear()`. Free helpers `error_reset`, `error_fail`, `error_fail_cat` take a
  `void *` so they also work where method-call sugar is not applied.
- C+ has no static member functions, so the C++ factory spellings do not exist:
  `Error()` is the success constructor and the free helper
  `error_fail(&error, code, message)` (or `error.set(...)`) builds a failure.
- Compatibility: `ok()` = `success()`, `failed_now()` = `has_error()`,
  `what()` = `message()`. `typedef Error error;` keeps C declarations
  compiling, but C+ code must spell the class `Error`. Prefer the new names
  in new code.
- Fallible functions return an `int` status (`STDLIB_OK`, `STDLIB_FAIL`, or
  `STDLIB_EOF`) or a value with `-1` as the failure sentinel, never terminate
  the process, and clear their `Error *status` out-parameter on entry.
- `message()` is bounded by `STDLIB_ERROR_SIZE` bytes and truncated to
  `STDLIB_ERROR_SIZE - 1` bytes; categories (`STDLIB_CATEGORY_*`) and exit
  codes are stable ABI.

## 4. Method vocabulary

Use these names only when the semantics match; keep existing names as
forwarding aliases where changing them would break callers.

| Name | Meaning |
|---|---|
| `is_valid()` | the object is in a usable state (constructed, open, live) |
| `is_empty()` | size is zero (valid and empty) |
| `has_error()` | a failure was recorded on an `Error` |
| `exists(...)` | named resource is present |
| `size()` | current element or byte count |
| `capacity()` | allocated space without reallocating |
| `clear()` | empty the contents, keep capacity/validity |
| `reset()` | return to the freshly constructed state |
| `close()` | release the underlying OS resource (idempotent) |
| `drop()` | destructor convention; releases storage, called automatically |
| `copy()` / `copy_from()` | deep copy; source unchanged |
| `move()` | transfer ownership; source left valid but empty |
| `message()`, `code()`, `category()` | `Error` accessors |
| `success()` | inverse of `has_error()` |

`clear()` vs `reset()` vs `drop()`: `clear()` empties contents, `reset()`
returns an object to its initial state, and `drop()` is the RAII destructor
convention (never required for stack values that the compiler drops).

## 5. Ownership and nullability

- Owned values free in `drop()`; views (`*View`, `*_view`) never own and fail
  closed (empty/0) when their owner is gone.
- A `NULL` argument is an invalid operation, not an empty string or zero-length
  buffer. Constructors may accept `NULL` as `""` for convenience, documented on
  the constructor; other operations reject it.
- Out-parameters are cleared before validation; on failure the caller's data is
  left untouched (failure atomicity).

## 6. Return and cleanup conventions

- Functions that can fail report failure with the documented sentinel
  (`-1`, `STDLIB_FAIL`) and fill the `Error *status` out-parameter.
- Boolean predicates return `int` (`0` false, non-zero true).
- Counts and capacities are `size_t`.
- Resources are released by `drop()` (RAII) or explicitly via `clear()` /
  `close()`; no public API leaks on a failure path.

## 7. Compatibility policy

- Never rename a symbol that appears in the C ABI or in generated code without
  an alias. Add the modern spelling as an alias or forwarding method, keep the
  old spelling working, and update this file and
  [CPLUS_API_MIGRATION.md](CPLUS_API_MIGRATION.md).
- Private implementation helpers live behind an internal prefix (`stdlib_`,
  `cplus_stl_`, `net_`, `_drop`), never in the public type/function vocabulary.
