# Known limitations after the correctness campaign

Status: 2026-12-28, `develop` at `0d99a5e5`; update:
[PR #856](https://github.com/haseeb-heaven/c-plus/pull/856) merged as
`0d4a7e07` (closing #848–#850).
This page lists what the compiler, runtime, analyzers and verification
tooling **cannot** establish today, with the evidence for each statement. It
does not replace [LIMITATIONS.md](../LIMITATIONS.md); it records the concrete
gaps the correctness audit behind
[#811](https://github.com/haseeb-heaven/c-plus/issues/811) confirmed or left
open.

Nothing here is a claim of complete memory safety, complete race freedom,
production readiness or 100 % stability; passing suites are evidence in their
stated scope, not proofs.

## 1. What the analyzer cannot see: cross-TU and indirect code

The static analysis runs per translation unit. It has no whole-program
view and no interprocedural summary for code it cannot open, so the honest
answer for those cases is **NOT ESTABLISHED** (or fail-closed rejection in
`--strict`):

- **Sibling-TU callees** — a thread entry or helper defined only in another
  TU has no summary; STRICT rejects with `[CPLUS-MULTITU]` / NOT ESTABLISHED
  rather than accepting (`cross_tu_callee`, `cross_tu_lock_helper`,
  `cross_tu_entry_no_body` in `tests/compiler/strict_concurrency_probes/`,
  which failed before #809 and now pass).
- **Indirect calls** — through a function pointer passed as a parameter or
  taken from a conditional expression, the concurrency analysis cannot resolve
  the target. STRICT now fails closed (`indirect_call_fnptr_thread_*`), DEFAULT
  emits a note only.
- **Thread entries with no body in the TU** — STRICT rejects via the
  `[CPLUS-FFI]` pointer-effect gate; DEFAULT records a note only.
- **Unknown externals on the host side while a thread runs** — STRICT now
  fails closed (#809); DEFAULT notes only.
- **FFI pointer effects** — calls through varargs or an unresolved `extern`
  reject in STRICT (`[CPLUS-FFI]`), but no summary is inferred for what the
  external code actually does; DEFAULT accepts and stays permissive for #47.
- **Raw pointers passed as arguments across a TU boundary** are not tracked;
  a stale handle whose allocator address was reused after freeing in another
  TU is UNSUPPORTED-BY-DESIGN (pointers stay one word, no generation token).
  STRICT fails closed on unknown provenance, DEFAULT is a note.

Reproduce the STRICT behavior with
`CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/strict_rules/run_strict_fail_closed.py`
(49 matrix entries) and the probes in `tests/compiler/strict_concurrency_probes/`.

## 2. Nullability (`[CPLUS-NONNULL]`) gaps

The check is a token-level declaration scan (see
[NULLABILITY_AND_OWNERSHIP.md](../NULLABILITY_AND_OWNERSHIP.md)), not a type
system and not flow-sensitive. Documented gaps that remain after
[#812](https://github.com/haseeb-heaven/c-plus/issues/812) (PR #823 opt-in
annotation) and [#851](https://github.com/haseeb-heaven/c-plus/issues/851):

- **Macro-expanded null from included headers / function-like macros** —
  object-like `#define` macros in the checked translation unit are resolved
  (`#define NOTHING NULL`, `#define ZERO (0)`, chained definitions, and
  `#if 0`/`#undef` handling), so `int *p = NOTHING;` is rejected. Still open:
  a null alias defined in an *included* header (only the literal `NULL`
  spelling is recognised across headers), and function-like macros such as
  `#define NIL() (0)`.
- **Parenthesized zero** — closed: `int *p = (0);`, `(((int *)0))`,
  `(void *)(0)` and `(int)(0)` are rejected like `0` and `(int *)0`.
- **Implicit zero-initialization and universal `{0}`** —
  - Closed for brace initializers of `cplus_nonnull` structs/pointer arrays:
    `{0}`, `{}`, an omitted top-level `cplus_nonnull` member, and uninitialized
    elements of a fixed-length `cplus_nonnull` pointer array are rejected.
    Union initializers are not checked for omitted members: only the active
    member is initialized, so `union U { cplus_nonnull int *p; int *q; } u = { .q = &v };`
    is accepted. `{0}`/`{}` zero-init checks only the active first union member
    (`union U { int x; cplus_nonnull int *p; } u = {0};` is accepted;
    `union U { cplus_nonnull int *p; } u = {};` is rejected).
  - Still open for nested designated initializers that initialize a nested
    leaf without touching sibling members (for example
    `Outer o = { .in.p = &v }` does not report an omitted `Inner.q`), and for
    an object declared **without any initializer** (`static struct Node g;` or
    `struct Node n;`), where C zero-initializes the aggregate implicitly; that
    is a plain-C declaration idiom (locals remain untracked well into the
    function body) and is not part of the token scan. Unannotated aggregates
    keep full plain-C `{0}` compatibility.
- **`nullptr` divergence (NULL-2)** — closed: `nullptr` is treated as an exact
  null constant in direct declarations, assignments, returns, arguments, and
  `cplus_nonnull` member initializers alike (mark the pointer
  `CPLUS_NULLABLE` to allow it).
- **Macro array bounds in brace-elision traversal** fall back conservatively
  when the bound is not a literal.
- **Member writes** (`node->next = NULL`) on unannotated fields are outside
  the check by design; enforcement is opt-in via `cplus_nonnull`.
- **No flow-sensitivity** — the analyzer does not prove a pointer non-null
  after a guard and does not track values from calls, parameters or arithmetic.
- Only `.cp`/`.hp` files are checked; `.c` files are plain C.

## 3. Ownership, lifetime and provenance residuals

- **Open cross-pass issues** —
  [#842](https://github.com/haseeb-heaven/c-plus/issues/842) (shadowed local
  pointer names share name-keyed release state in `AstSafetyCheck.cpp` /
  `StaticBoundsCheck.cpp`) and
  [#843](https://github.com/haseeb-heaven/c-plus/issues/843) (overwriting one
  owned alias while another live alias holds the allocation is rejected as a
  leak/double free). The provenance half of both is fixed in #855; the other
  passes remain name-keyed.
- **Loop/switch joins with `free` then `break`/`continue`** still drop
  may-freed state and are accepted on both baseline and post-fix builds (noted
  by the independent reviewer of #855).
- **Loop-carried double release** (`for (...) free(p)` with `p` not rebound)
  is accepted by the static pass and trapped at runtime with
  `CPLUS_EXIT_DOUBLE_FREE` (104); the static pass is not a loop fixpoint.
- **Dataflow through memory** — storing an address into a local array element
  and reloading it is outside the token-level out-parameter escape check;
  full borrow intervals are unsupported (only same-call and single
  cross-statement alias forms are checked; see
  [spec/models/borrow-exclusivity.md](../spec/models/borrow-exclusivity.md)).
- **Stale contract map** — after a detected contract-file content swap the
  previously loaded `contracts` map is still returned by `libcEffect()`;
  STRICT reports the recorded contract issue at call sites, so there is no
  CLI safety bypass, but the API state contradicts the "do not mix contract
  sets" intent (recorded as unresolved, low severity, in the #811 target 2
  report).
- **No complete borrow checker, typed lifetimes or temporal safety**; a plain
  C `free` stays a note for C-interop buffers.

## 4. Concurrency: static lockset analysis, not race freedom

- Data-race analysis is a **static lockset pass**, not a verified lock
  discipline or a race-freedom proof. `tests/compiler/data_race` (15/0) and
  `tests/compiler/concurrency` (58/0) are pass/fail fixtures, not a guarantee.
- Library externals are classified from an explicit table (#809). Functions not
  in the table fail closed in STRICT; in DEFAULT they are notes. The table
  cannot capture an external's real internal state if the table entry is
  wrong — it is an evidence-backed classification, not a proof.
- `pthread_mutex_trylock` / `mtx_trylock` condition forms are handled for the
  tested shapes; arbitrary condition expressions are not modelled.
- The race analyzer produces a **false positive** on the compiler-generated
  `static __thread cplus_rethrow_exc` slot when a worker contains `try`/`catch`
  (reported by the #811 target 3 audit; the variable is thread-local and safe
  in practice, but `__thread` globals are not treated as thread-local by the
  race pass).
- Cross-TU helpers, indirect calls, and bodyless thread entries are NOT
  ESTABLISHED (see §1); none of these is claimed safe in DEFAULT.

## 5. RAII and exceptions

- C+ exceptions are `setjmp`/`longjmp`: **no destructor runs during
  propagation** by design. The compiler now rejects direct `throw`/throwing
  helpers that would bypass a live owner (`#834`) and `longjmp` out of a live
  `try` (`#835`), and requires every `try` to have a `catch` (`#836`).
- There is no user-facing non-throwing contract; the only accepted proof is a
  same-TU definition with no throw. Unresolved function-pointer calls or
  cross-TU calls reject in STRICT and stay permissive in DEFAULT (issue #47
  area).
- Fixed after the campaign: the `tests/compiler/throw_alias` STRICT false
  positive on a function pointer assigned a resolved non-throwing function, and
  the `tests/compiler/raii_adversarial` goto cases (destructors now run at the
  jump site for scopes left by `goto`; the warning remains).
- `longjmp` whose `setjmp` is inside the same `try` is rejected as a hard error
  by the new active-exception-block rule (reviewer note on #853); this is a
  deliberate conservative over-rejection.

## 6. Bounds and arithmetic

- Pre-existing failures that were **not** fixed by the campaign:
  three `tests/compiler/static_bounds_issues` cases and
  `tests/compiler/pointer_provenance` case `pos_struct_field_in_bounds`
  (STRICT rejects `cplus_release(s.p)` on a struct-field array, reported as
  unknown provenance).
- `p = (k + 1) + p;` (a nested commuted compound expression) still emits
  invalid C; only the direct commuted form is fixed (#830). Huge unsigned
  indices are clamped to `LONG_MAX` in the diagnostic text.
- Checked arithmetic traps cover signed overflow, narrowing, division/modulo
  and float-to-int; **unsigned wrap is allowed** (C semantics). Runtime traps
  are required for dynamic indices — a static pass is not sound for values it
  cannot fold (see [LIMITATIONS.md](../LIMITATIONS.md) §7).
- 2-D VLA lowering remains host-VLA (runtime bounds guards fire for constant
  row extents).

## 7. Code generation and templates

- Open follow-ups filed by the #811 target 5 audit:
  [#857](https://github.com/haseeb-heaven/c-plus/issues/857) templates defined
  in `.hp` headers are stripped/unusable from including TUs;
  [#858](https://github.com/haseeb-heaven/c-plus/issues/858) out-of-line method
  definitions for `.hp`-declared classes are not lowered;
  [#859](https://github.com/haseeb-heaven/c-plus/issues/859) template
  deduction from a class-method call mis-deduces `T`.
- The #848/#849/#850 fixes were merged in PR
  [#856](https://github.com/haseeb-heaven/c-plus/pull/856) as `0d4a7e07`
  (template monomorphisation internal linkage, grouped function-pointer
  template type arguments, `auto fp = fn;` decay); the regression suite
  `tests/abi/codegen_cross_tu/run.sh` is on `develop` (12/12).
- `string_view<char>` cannot be initialized directly from a
  `string<...>.c_str()` expression (rewriter emits invalid C++); bind the
  pointer to a local first (recorded in the #861 README audit).

## 8. Driver and toolchain

- Two pre-existing `tests/compiler/driver_issue_235` expectation mismatches
  for the updated `--ld-path` diagnostic wording (7/9).
- `tests/visibility`'s `cross_tu_public_link_and_run` expects a build tree
  named `build/` containing `libcplus_runtime.a`; with any other build
  directory it fails for the path, not for a product defect.
- No claim of complete driver safety; sanitizer availability depends on the
  selected backend probe (see §10).

## 9. Runtime and standard library

- Pre-existing failing stdlib runners on the audit baseline (recorded in the
  E2E audit at `951511a1`) and not repaired by this campaign:
  - `tests/stdlib/container_safety/run.sh` — harness summary-format mismatch
    plus a strict lifetime diagnostic on metadata queries;
  - `tests/stdlib/allocation_failure/run.sh` — bad summary and strict
    non-null diagnostics in test hooks;
  - `tests/stdlib/memory_ownership/run.sh` and `tests/stdlib/arena/run.sh` —
    strict build failures in the test fixtures;
  - `tests/stdlib_migration/run_containers_json.sh` and
    `run_modern_datastack.sh` — stale runners referencing missing example
    files.
- The #166/#844 scan-validation and #467 print-buffer/TLS guards are restored
  and covered (`tests/runtime/issues_164_166/run_suite.py` 15/0,
  `tests/runtime/run_runtime_tests.sh` 13/13), but the allocator metadata
  analysis is a review plus targeted assertions, not a formal proof.
- `tests/stdlib/allocation_failure` and `container_safety` remain known red;
  do not read a green `tests/run_tests.sh` as covering them.

## 10. Verification tooling, sanitizers and the darwin sandbox

- **ESBMC and Frama-C are UNAVAILABLE on the local macOS host** (tools are not
  installed); qualification records them as `UNAVAILABLE`, never as a pass. On
  CI where they are installed, ESBMC reports `BOUNDED_PASS` at an unwind bound
  (never `PROVEN`) and Frama-C Eva reports `PASS` for no alarm in scope (an
  abstract-interpretation result, not an ACSL proof); WP and E-ACSL are not
  delivered. See [VERIFICATION.md](../VERIFICATION.md).
- **Sanitizers on this host:** MSan is unsupported on macOS arm64; the system
  Apple clang 16 backend rejects ASan/TSan unless a toolchain workaround
  (`-isysroot` with Homebrew clang) is used; UBSan and `integer` work. The
  sanitizer-verification pass built a compiler-side ASan+UBSan binary
  (`-DCPLUS_SANITIZE_FUZZ=ON`) and found no sanitizer reports in the affected
  suites; that is evidence for those runs, not a general MSan/TSan guarantee.
- **Darwin sandbox** — `CPLUS_API_EXECUTION=sandboxed` has no Linux sandbox
  on macOS, so `services/api` sandbox tests fail locally (190/192 tests pass;
  the `api-security` qualification gate is FAIL on macOS and green on the
  Linux CI job). The qualification matrix records `api.contract` and
  `api.isolation` as FAIL for this host.
- **Host load** — timing-bounded tests (serverless API budgets, 30 s
  compile-examples spawns) fail unpredictably when the shared laptop is
  saturated; every such red result was re-measured before classification.

## 11. Platform and target coverage

- **Runtime ABI evidence** exists for `linux-x86-64`, `linux-arm64` and
  `macos-arm64`. Windows is compile-only in the portability gate (release
  smoke programs ran in the release dry run, but no Windows runtime ABI
  claim is made by the ABI gate). 32-bit/ILP32, big-endian and non-host
  calling conventions are **NOT_TESTED**.
- **Browser WASM frontend** — lowering plus token-level checks only; no
  Clang AST/ownership analysis, and `STRICT` requests fail closed. Same-C
  and same-function checks differ from native (see
  [WEBASSEMBLY.md](../WEBASSEMBLY.md) §5).
- **`wasm32-wasi`** — no sanitizers, no threads, no `--auto-runtime`,
  `run` unsupported; WASI isolation is host policy, not a compiler guarantee.
- The qualification coverage matrix
  (`tests/safety_qualification/coverage_matrix.json`) records the
  `NOT_TESTED` / `UNSUPPORTED` entries explicitly: `release.reproducible`,
  `target.linux-arm64`, `target.windows-runtime`, `target.wasm32`,
  `fuzz.runtime_allocator`, plus `ownership.reuse`, `control_flow.joins`,
  `control_flow.goto_switch` and `borrow.exclusivity` as UNSUPPORTED-by-design
  (STRICT fails closed where applicable).

## 12. Evidence

- Per-subsystem results, issue/PR receipts and the scorecard:
  [FINAL_CORRECTNESS_AUDIT.md](FINAL_CORRECTNESS_AUDIT.md).
- Verification matrix with commands and baseline/post numbers:
  [SAFETY_QUALIFICATION_MATRIX.md](SAFETY_QUALIFICATION_MATRIX.md).
- Detailed product limits: [LIMITATIONS.md](../LIMITATIONS.md),
  [NULLABILITY_AND_OWNERSHIP.md](../NULLABILITY_AND_OWNERSHIP.md),
  [abi/ABI_LIMITS.md](../abi/ABI_LIMITS.md),
  [VERIFICATION.md](../VERIFICATION.md).
- Executable coverage matrix: `tests/safety_qualification/coverage_matrix.json`;
  qualification runner: `tests/safety_qualification/run_qualification.py`.
