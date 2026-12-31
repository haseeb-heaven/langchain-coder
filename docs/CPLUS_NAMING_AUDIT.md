# C+ naming and API audit (stdlib)

Scope: every public header under `stdlib/` — 110 headers at the audit
baseline, 118 after the iterator/algorithm (#996), filesystem (#1003),
process/signal (#1004) and random API merges; the newer headers use the same
`Error` type after migration. Baseline: `develop` at `e2ab400f` plus the changes in this
branch. The rules being audited are in
[STDLIB_API_CONVENTIONS.md](STDLIB_API_CONVENTIONS.md); the migration steps are
in [CPLUS_API_MIGRATION.md](CPLUS_API_MIGRATION.md).

Method: static scan of every header for `class` declarations, `static inline`
functions, macros, abbreviated parameter names (`f`, `fp`, `dir`, `fs`, `err`,
`ctx`, `buf`, `ptr`, `len`, `src`, `dst`, `tmp`, `argc`, `argv`), `cplus_`
prefixed public names, and method vocabulary on each public class; each finding
was checked against the C ABI and existing callers before a change was made.

## 1. Summary by module

| Module | Headers | Classes | Lowercase class names (kept as lowered name, modern alias added) | Abbreviated public parameters found | Action in this change |
|---|---:|---:|---:|---:|---|
| Error handling | 1 | 1 | 0 | 0 public (internal `stdlib_` helpers only) | `error` -> `Error`; modern method vocabulary; legacy alias and forwarding methods |
| Strings | 6 | 4 | 4 | 9 | Audit only; `error` -> `Error` call-site migration; class aliases not feasible without compiler support |
| Containers | 44 | 22 | 22 | 19 | Audit only; `ctl/*` and `stl/*` are owned by open container PRs |
| Memory and allocators | 13 | 8 | 8 | 132 | Audit only; internal `stdlib_*` helpers keep ABI parameter names |
| Filesystem | 2 | 1 | 1 | 6 | Not edited: owned by the File/Directory/Path work |
| File I/O and logging | 3 | 1 | 1 | 0 | `err` -> `status`, `buf` -> `buffer` in `io.hp`; `err` -> `status` in `log.hp` |
| Networking | 3 | 5 | 5 | 4 | `err`/`buf` renamed in `net.hp`, `http.hp`; `error` -> `Error` call-site migration |
| Threading and async | 2 | 6 | 6 | 6 | Audit only; `thread.hp` owned by open concurrency PR #993 |
| Atomics | 1 | 2 | 2 | 0 | Audit only |
| Mathematics | 7 | 31 | 2 | 0 | Already consistent (`Vec2d`, `ColorRGB`, `Meters`, ...) |
| Algorithms and utilities | 10 | 18 | 14 | 5 | Audit only |
| Time | 1 | 0 | 0 | 2 | Audit only |
| Graphics, media and UI | 16 | 17 | 16 | 51 | Audit only; many C-ABI-style `cplus_gfx_*` helpers noted below |
| Data interchange (JSON) | 1 | 3 | 3 | 2 | `err`/`buf`/`fp` renamed; `error` -> `Error` call-site migration |
| **Total** | **110** | **119** | **85** | **238** | |

Random numbers: `stdlib/random.hp` adds the `Random` class and splitmix
helpers; its `error *err` parameters were migrated to `Error` with the rest
of the branch.

## 2. Implemented changes

### 2.1 Error handling (`stdlib/error.hp`)

- `class error` is renamed to `class Error`.
- Canonical method vocabulary: `success()`, `has_error()`, `code()`,
  `category()`, `message()`, `clear()`, `set()`, `set_category()`.
- Legacy methods `ok()`, `failed_now()`, `what()` remain as forwarding methods.
- `typedef Error error;` remains for C callers that spell the type in
  declarations. C+ callers use `Error` (constructor/method lowering resolves
  only the exact class identifier, so the typedef does not support `error()`
  or method calls in C+); all in-repository C+ callers were migrated.
- `Error()` constructs a successful error; `error_fail(&error, code, message)`
  and `error.set(...)` construct a failure (C+ has no static member functions,
  so `Error::success()` / `Error::failure()` are documented equivalents).
- Category and exit-code constants are untouched (stable ABI).

### 2.2 Type names

`error` -> `Error` is implemented as a real class rename (see §2.1), and all
in-repository call sites were migrated. `typedef Error error;` remains for C
callers.

The other candidate class spellings (`String`, `StringView`, `Connection`,
`Listener`, `HttpClient`, `Json`, ...) were **not** introduced: C+ resolves
constructor-call sugar and method calls only for the exact declared class
identifier, so macro and typedef aliases compile for declarations but fail for
`String s = String("x");` and `s.size()`. Renaming the class itself changes
lowered C struct/method symbols and needs a full call-site migration, so it is
left as an open finding (§4) rather than shipped as a half-working alias.

### 2.3 Parameter names (ABI-neutral)

- `stdlib/net.hp`: `err` -> `status`, `buf` -> `buffer`.
- `stdlib/http.hp`: `err` -> `status`, `buf` -> `buffer`.
- `stdlib/json.hp`: `err` -> `status`, `fp` -> `stream`, `buf` -> `buffer`.
- `stdlib/io.hp`: `err` -> `status`, `buf` -> `buffer`.
- `stdlib/log.hp`: `err` -> `status`.

## 3. Names that violate the policy and must stay for compatibility

These are established public names whose rename would break existing source or
the C ABI. They remain valid; modern aliases or migration notes are the only
allowed changes for them.

| Category | Names that must stay | Reason |
|---|---|---|
| C ABI runtime | `cplus_alloc`, `cplus_realloc`, `cplus_release`, `cplus_fatal`, `cplus_exit_code`, `cplus_log` | established runtime ABI |
| Checked allocator | `stdlib_alloc`, `stdlib_calloc`, `stdlib_release`, `stdlib_allocate`, `stdlib_reallocate`, `stdlib_deallocate`, `stdlib_state`, `STDLIB_*` macros | established stdlib ABI; parameter names only changed where ABI-neutral |
| Template lowering | `cplus_stl_*`, `cplus_ctl_*`, `cplus_stl_scope` | emitted by the compiler/template lowering; internal detail users do not type |
| Legacy class names | `string`, `string_view`, `error`, `connection`, `listener`, `http`, `http_headers`, `http_client`, `json`, `json_view`, `json_builder`, and the other 74 lowercase class names | public typedefs, lowered C struct tags and generated method symbols depend on them |
| Established C library | `malloc`, `free`, `strlen`, `memcpy`, ... | C standard library |

## 4. Open naming findings (not changed in this PR)

| Header(s) | Finding | Recommended action |
|---|---|---|
| `stdlib/bool.hp` | `cplus_bool_true`, `cplus_bool_false`, `cplus_bool_not`, `cplus_bool_and`, `cplus_bool_or` are public functions with the `cplus_` prefix | Add public descriptive spellings (`bool_true`, ...) as aliases, keep the lowered names internal |
| `stdlib/gfx_sdl3.hp` | public `cplus_gfx_*` helpers and `cplus_gfx_window` typedef | Rename to descriptive `Gfx*`/`gfx_*` names with compatibility aliases (C ABI check needed) |
| `stdlib/stl_policies.hp` | public class `cplus_stl_scope` | Rename with an alias (internal lowering name may stay) |
| lowercase classes (`arena`, `vector`, `mutex`, `file`, ...) | class names are lowercase | Introduce `Arena`, `Vector`, `Mutex`, `File`, ... aliases as their owners allow; lowered C symbols stay unchanged |
| `stdlib/memory.hp`, `stdlib/allocator.hp`, `stdlib/arena.hp`, `stdlib/mempool.hp`, `stdlib/datastack.hp`, `stdlib/scoped_mem.hp`, `stdlib/view_lifetime.hp`, `stdlib/lifetime_adapt.hp`, `stdlib/alloc_iface.hp`, `stdlib/cplus_stack.hp`, `stdlib/gsl_adapt.hp` | `err`, `ptr`, `buf`, `len`, `ctx`, `src`, `dst` parameter names in `stdlib_*` functions | Rename parameters per module owner (ABI-neutral) |
| `stdlib/fs.hp`, `stdlib/file.hp` | lowercase class `file`, `err`/`buf` parameters | Owned by the File/Directory/Path change; do not edit here |
| `stdlib/thread.hp`, `stdlib/async.hp` | `err`, `buf` parameters | `thread.hp` is owned by open PR #993 |
| `stdlib/ctl/*`, `stdlib/cplus_stl/*`, `stdlib/stl/*` | lowercase classes, `cplus_*`/`cplus_stl_*` helper names, abbreviated parameters | Owned by open container PRs #995/#1002 |
| `stdlib/graphics.hp`, `stdlib/audio.hp`, `stdlib/video.hp`, `stdlib/image.hp`, `stdlib/window.hp`, `stdlib/widgets.hp`, `stdlib/mesh3d.hp`, `stdlib/scene3d.hp`, `stdlib/cli.hp`, `stdlib/time.hp`, `stdlib/web.hp`, `stdlib/input.hp`, `stdlib/text.hp` | abbreviated parameters (`err`, `buf`, `ctx`, `len`) | Follow-up per module; all ABI-neutral |

## 5. Verification claim

The changes in §2 are covered by `tests/stdlib/error_api_modern_test.cp`
(modern `Error` API and legacy method forwarders). The full verification run
and its exact results are recorded in the PR description; this page records
what was audited and changed, not a claim that every remaining finding has
been fixed.
