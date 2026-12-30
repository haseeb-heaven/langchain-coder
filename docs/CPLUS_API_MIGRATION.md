# C+ public API migration guide

Status: the changes in this document are implemented on `develop` (stdlib
headers and tests). The `Error` class rename is a source-level migration:
all in-repository callers have been updated in the same change.

## 1. `Error` (modernized)

The error class is now `Error` (was `error`) and its vocabulary is:

| Purpose | API | Legacy method (still works) |
|---|---|---|
| Construct a successful error | `Error error = Error();` | - (type name changed) |
| No failure recorded? | `error.success()` | `error.ok()` |
| Failure recorded? | `error.has_error()` | `error.failed_now()` |
| Exit code | `error.code()` | unchanged |
| Stable category | `error.category()` | unchanged |
| Message text | `error.message()` | `error.what()` |
| Clear back to success | `error.clear()` | unchanged |
| Record a failure | `error.set(code, message)` / `error_fail(&error, code, message)` | unchanged |
| Record a categorized failure | `error.set_category(category, code, message)` / `error_fail_cat(...)` | unchanged |

Before / after:

```cpp
/* before */
error err = error();
if (!err.ok()) {
    println("failed: {}", err.what());
    return;
}

/* after */
Error error = Error();
if (error.has_error()) {
    println("failed: {}", error.message());
    return;
}
```

The type/constructor name itself is not retained as a C+ alias: the old
spelling must be migrated (the `ok`/`failed_now`/`what` methods still work).

### `Error::success()` and `Error::failure()`

C+ has no static member functions (`Class::method` only names out-of-line
method definitions in this language), so the C++ factory spellings are not
available. The equivalents are:

- `Error::success()` -> `Error error = Error();` (a default-constructed
  `Error` is already successful).
- `Error::failure(code, message)` -> `error_fail(&error, code, message)` or
  `error.set(code, message)` on an `Error` value.

The free helpers `error_reset`, `error_fail`, and `error_fail_cat` are
unchanged and still work inside contexts where method-call sugar is not
applied.

### Compatibility

- `stdlib/error.hp` keeps `typedef Error error;` for C callers that spell the
  type in declarations. C+ callers must use `Error`: constructor and method
  call lowering resolves the exact class identifier, so the typedef cannot
  support `error e = error();` or `e.ok()` in C+.
- The legacy methods `ok()`, `failed_now()`, and `what()` forward to
  `success()`, `has_error()`, and `message()`. Remove them in a later major
  release once callers are migrated.

## 2. Class name modern spellings (not yet available)

The owner's candidate spellings (`String`, `StringView`, `Connection`,
`Listener`, `HttpClient`, `Json`, `File`, ...) are **not** introduced in this
change. A macro (`#define String string`) or a typedef (`typedef string
String;`) does not work in C+: C+ only applies constructor-call sugar and
method-call lowering to the exact declared class identifier. Aliases would
therefore compile only for declarations and fail for `String s =
String("x");` and `s.size()`.

Renaming the class itself (`class string` -> `class String`) would change the
lowered C struct tags and method symbols and requires migrating every call
site (including the open string and container work); it is recorded as an open
finding in [CPLUS_NAMING_AUDIT.md](CPLUS_NAMING_AUDIT.md) rather than done
half-way.

## 3. Parameter names (no ABI impact)

Parameter names are not part of the C ABI. The following public headers were
cleaned of cryptic parameter names; call sites do not change.

| Header | Renamed parameter |
|---|---|
| `stdlib/net.hp` | `err` -> `status`, `buf` -> `buffer` |
| `stdlib/http.hp` | `err` -> `status`, `buf` -> `buffer` |
| `stdlib/json.hp` | `err` -> `status`, `fp` -> `stream`, `buf` -> `buffer` |
| `stdlib/io.hp` | `err` -> `status`, `buf` -> `buffer` |
| `stdlib/log.hp` | `err` -> `status` |

Remaining headers are listed in [CPLUS_NAMING_AUDIT.md](CPLUS_NAMING_AUDIT.md).

## 4. Deliberately not changed (compatibility and ownership)

- **C ABI symbols** stay exactly as they are: `stdlib_*`, `cplus_alloc`,
  `cplus_release`, `stdlib_state`, `cplus_exit_code`, and the
  `cplus_stl_*` / `cplus_ctl_*` helpers emitted by the template lowering.
- **Lowercase class names** are kept for every class except `error`
  (`Error` now), because the lowered C symbols and the public C struct typedefs
  depend on them.
- **`stdlib/fs.hp` and `stdlib/file.hp`** are owned by the concurrent
  File/Directory/Path work and were not edited here. Their modern spellings
  (`File`, `Directory`, `Path`) arrive with that change.
- **`stdlib/string.hp` method changes** (for example adding `is_valid()` next
  to `valid()`) are deferred to the open string-modernization work
  (haseeb-heaven/c-plus#995) so the two diffs do not collide.
- **`stdlib/thread.hp`** is deferred to the open concurrency work
  (haseeb-heaven/c-plus#993).
