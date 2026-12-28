# Final correctness audit — C+ 0.4.0-alpha defect campaign

Status: campaign record, 2026-12-28.
Base: `develop` at `631cb41c` (pre-campaign, 2026-12-27).
Final audited head: `develop` at `0d99a5e5` (2026-12-28). Update:
[PR #856](https://github.com/haseeb-heaven/c-plus/pull/856) merged as
`0d4a7e07` (closing #848–#850); its regression suite
`tests/abi/codegen_cross_tu/run.sh` is on `develop` and passes 12/12.

This page records the source-level correctness audit tracked by
[#811](https://github.com/haseeb-heaven/c-plus/issues/811) and the
compiler-concurrency defect set
[#809](https://github.com/haseeb-heaven/c-plus/issues/809),
[#810](https://github.com/haseeb-heaven/c-plus/issues/810),
[#812](https://github.com/haseeb-heaven/c-plus/issues/812),
[#813](https://github.com/haseeb-heaven/c-plus/issues/813),
[#814](https://github.com/haseeb-heaven/c-plus/issues/814).

Acceptance rules applied throughout: a source suspicion was not called a
defect until a minimal reproducer showed wrong behaviour; each confirmed defect
was filed as its own issue, fixed on a branch, and covered by a regression test
that failed before and passed after the fix; no test or `STRICT` rule was
deleted or weakened; no C ABI or public API changed. The prerequisite detailed
limits remain in [LIMITATIONS.md](../LIMITATIONS.md); the verification matrix is
in [SAFETY_QUALIFICATION_MATRIX.md](SAFETY_QUALIFICATION_MATRIX.md); the honest
remaining gaps are in [KNOWN_LIMITATIONS.md](KNOWN_LIMITATIONS.md).

Evidence used: the audit-agent reports and issue/commit receipts linked per
section. Where a fix is still an open pull request it is marked **open PR**.

## Summary

- 25 confirmed defects fixed on `develop` during the campaign (24 in the
  defect set plus audit backlog, and #805 from the same wave):
  - defect set #809, #810, #812, #813, #814 in
    [#822](https://github.com/haseeb-heaven/c-plus/pull/822) (`90065a69`),
    supported by [#815](https://github.com/haseeb-heaven/c-plus/pull/815),
    [#816](https://github.com/haseeb-heaven/c-plus/pull/816),
    [#817](https://github.com/haseeb-heaven/c-plus/pull/817),
    [#818](https://github.com/haseeb-heaven/c-plus/pull/818),
    [#819](https://github.com/haseeb-heaven/c-plus/pull/819),
    [#820](https://github.com/haseeb-heaven/c-plus/pull/820),
    [#821](https://github.com/haseeb-heaven/c-plus/pull/821),
    [#823](https://github.com/haseeb-heaven/c-plus/pull/823);
  - audit backlog (#811 targets 1–8): #824, #826, #827, #828, #830, #831,
    #832, #833, #834, #835, #836, #837, #838, #839, #840, #841, #844, #845,
    #851 — merged in [#825](https://github.com/haseeb-heaven/c-plus/pull/825),
    [#829](https://github.com/haseeb-heaven/c-plus/pull/829),
    [#846](https://github.com/haseeb-heaven/c-plus/pull/846),
    [#847](https://github.com/haseeb-heaven/c-plus/pull/847),
    [#852](https://github.com/haseeb-heaven/c-plus/pull/852),
    [#853](https://github.com/haseeb-heaven/c-plus/pull/853),
    [#854](https://github.com/haseeb-heaven/c-plus/pull/854),
    [#855](https://github.com/haseeb-heaven/c-plus/pull/855),
    [#860](https://github.com/haseeb-heaven/c-plus/pull/860);
  - the earlier concurrency false positive #805
    ([#805](https://github.com/haseeb-heaven/c-plus/pull/805), `01bba092`).
- 3 confirmed defects were fixed in PR
  [#856](https://github.com/haseeb-heaven/c-plus/pull/856) (#848, #849, #850),
  merged as `0d4a7e07`.
- 6 confirmed defects remain open/unresolved: #842, #843 (cross-pass
  name-keyed residuals), #857, #858, #859 (codegen follow-ups), and the
  cross-TU aggregate-pointer-field ownership summary gap recorded in
  [KNOWN_LIMITATIONS.md](KNOWN_LIMITATIONS.md).
- No claim of complete memory safety, complete race freedom, or 100 % stability
  is made. Each subsystem below states exactly what the suite proves.

## 1. Memory safety (provenance, lifetime, concurrency, nullability, format checks)

**Files inspected:**
`compiler/Analysis/ProvenanceAnalysis.cpp`,
`compiler/Analysis/OwnershipAnalysis.cpp` (cross-pass interaction),
`compiler/Analysis/ConcurrencyAnalysis.cpp`,
`compiler/Sema/NonNullCheck.cpp`,
`compiler/Sema/AstSafetyCheck.cpp` (scanf format parser, pointer effects),
`compiler/Sema/StaticBoundsCheck.cpp` (globals/param classification),
with `docs/spec/models/data-races.md` and `docs/NULLABILITY_AND_OWNERSHIP.md`.

**Confirmed defects fixed:**

| Issue | Defect | Fix / receipt |
| --- | --- | --- |
| [#814](https://github.com/haseeb-heaven/c-plus/issues/814) | `sharedLocation()` did not resolve `&global` / `&obj.field` / `&array[i]` / casts / pointer copies; alias state was keyed by variable name | PR [#822](https://github.com/haseeb-heaven/c-plus/pull/822) `90065a69`, supported by PR [#818](https://github.com/haseeb-heaven/c-plus/pull/818) and [#820](https://github.com/haseeb-heaven/c-plus/pull/820) |
| [#809](https://github.com/haseeb-heaven/c-plus/issues/809) | Shared-state libc externals (`localtime`/`gmtime`/`strtok`/`strerror`/`getenv`/`rand`) treated as thread-safe; indirect calls and host-side unknown externals not fail-closed; bodyless thread entries noted only; try-lock success branch wrong; callee/global-pointer aliases missed | PR [#822](https://github.com/haseeb-heaven/c-plus/pull/822) with [#815](https://github.com/haseeb-heaven/c-plus/pull/815) probes and [#820](https://github.com/haseeb-heaven/c-plus/pull/820) |
| [#810](https://github.com/haseeb-heaven/c-plus/issues/810) | scanf parser mis-handled `%%`, ignored `%[...]` scansets, accumulated widths in unchecked `int`, mis-indexed suppressed conversions, and missed wide (`%ls`/`%S`) destinations | PR [#822](https://github.com/haseeb-heaven/c-plus/pull/822) with [#816](https://github.com/haseeb-heaven/c-plus/pull/816) (`tests/compiler/scanf_format/`, 23 cases) |
| [#812](https://github.com/haseeb-heaven/c-plus/issues/812) | Aggregate pointer initializers were not traversed for `cplus_nonnull` members | PR [#822](https://github.com/haseeb-heaven/c-plus/pull/822) with [#819](https://github.com/haseeb-heaven/c-plus/pull/819) and [#823](https://github.com/haseeb-heaven/c-plus/pull/823) (opt-in `cplus_nonnull`); [#851](https://github.com/haseeb-heaven/c-plus/issues/851) brace-elision follow-up in PR [#852](https://github.com/haseeb-heaven/c-plus/pull/852) `0d99a5e5` |
| [#851](https://github.com/haseeb-heaven/c-plus/issues/851) | C11 brace-elided nested/array aggregate initializers bypassed the `cplus_nonnull` member check | PR [#852](https://github.com/haseeb-heaven/c-plus/pull/852) `0d99a5e5`, `tests/compiler/nonnull/neg_aggregate_*_elided.cp` |
| [#838](https://github.com/haseeb-heaven/c-plus/issues/838) | `&free`/`&cplus_release` function-pointer targets not resolved, bypassing STRICT release checks | PR [#855](https://github.com/haseeb-heaven/c-plus/pull/855) `7761578e` |
| [#839](https://github.com/haseeb-heaven/c-plus/issues/839) | Branch/loop joins used `a.freed && b.freed` and ignored `retired`, accepting conditional/loop UAF through integer round-trip | PR [#855](https://github.com/haseeb-heaven/c-plus/pull/855) `7761578e` |
| [#840](https://github.com/haseeb-heaven/c-plus/issues/840) | Checked-realloc failure branch with compound condition (`grown == NULL && ...`) rejected as stale | PR [#855](https://github.com/haseeb-heaven/c-plus/pull/855) `7761578e` |
| [#841](https://github.com/haseeb-heaven/c-plus/issues/841) | `free(*pp)` where `pp = &p` rejected as non-heap stack pointer | PR [#855](https://github.com/haseeb-heaven/c-plus/pull/855) `7761578e` |
| [#813](https://github.com/haseeb-heaven/c-plus/issues/813) | Unconditional `DBG qput` stderr output in `NonNullCheck.cpp` | PR [#822](https://github.com/haseeb-heaven/c-plus/pull/822) with `tests/cli/clean_stderr_test.sh` (PR [#817](https://github.com/haseeb-heaven/c-plus/pull/817)) |
| (no issue; reported in PR [#805](https://github.com/haseeb-heaven/c-plus/pull/805)) | Function parameters mis-classified as shared globals by the race check (cgrep build regression) | PR [#805](https://github.com/haseeb-heaven/c-plus/pull/805) `01bba092`, regression `race_param_write_ok` |

**Found clean (fix confirmed, no defect):** direct alias invalidation,
integer round-trip provenance, direct double release, checked-realloc
success/failure paths, same-function use-after-release (covered separately by
the WASM frontend), and the `tests/compiler/data_race` suite. Malformed input
to the nullability checker is token-level and rejected/admitted as documented in
[NULLABILITY_AND_OWNERSHIP.md](../NULLABILITY_AND_OWNERSHIP.md).

**Remaining limitations:** [#842](https://github.com/haseeb-heaven/c-plus/issues/842)
and [#843](https://github.com/haseeb-heaven/c-plus/issues/843) are open for
name-keyed state in `AstSafetyCheck.cpp` / `StaticBoundsCheck.cpp` (the
provenance half is fixed); loop- and switch-carried `free` with
`break`/`continue` still loses may-freed state; dataflow through memory and
full borrow intervals are unsupported; loop-carried double release is
runtime-trapped rather than statically proven; stale cross-TU handles remain
UNSUPPORTED-BY-DESIGN; data-race analysis is a static lockset pass, not race
freedom. Full list: [KNOWN_LIMITATIONS.md](KNOWN_LIMITATIONS.md).

## 2. Ownership and contracts

**Files inspected:** `compiler/Analysis/OwnershipAnalysis.cpp` (contract
loading/validation, `hasPointerEffectSignature`/`carriesPointer`,
libc/builtin effect tables, cross-TU summary extraction),
`compiler/Analysis/OwnershipSummary.cpp` (sidecar read/write),
`compiler/Driver/Driver.cpp` (STRICT contract canonicalisation, sibling summary
loading), `compiler/Sema/AstSafetyCheck.cpp` (contract reporting, sibling
summaries).

**Confirmed defect fixed:**

- [#837](https://github.com/haseeb-heaven/c-plus/issues/837) — the STRICT
  unverified-extern gate missed pointer-bearing aggregates wrapped in
  `_Atomic` (`struct Box { _Atomic(int *) p; }`). `carriesPointer()` now
  recurses through `clang::AtomicType`. Fixed in
  PR [#854](https://github.com/haseeb-heaven/c-plus/pull/854) `6eb50f37`;
  regression suite `tests/compiler/ownership_contracts/run_suite.py`
  (8 cases). Reproducer before fix: `c+ -fsyntax-only --strict` exited 0;
  after: `[CPLUS-FFI]` error.

**Found clean (PASS):** malformed/hostile contract JSON fails closed with
`[CPLUS-LIBC]` (invalid JSON, wrong version, missing/unknown fields, empty
contract, env contract naming the extern still rejected by `[CPLUS-FFI]`);
cross-TU ownership summaries for straight-line frees, double free, leak,
use-after-move, duplicate transfer and borrows
(`tests/compiler/ownership_summary/run_suite.py`, 13/0); variadic and
unknown-extern calls fail closed in STRICT (`tests/compiler/ownership_lifetime`,
94/0); `tests/compiler/libc_contract_matrix` 29/0.

**Remaining limitations:** by-value struct pointer fields are not modelled by
the ownership sidecar (NOT ESTABLISHED); dereferenced callback form
`(*cb)(p)` emits `frees=-`; after a detected contract-file swap the previously
loaded contract map is still returned by `libcEffect()` (STRICT reports the
contract issue at call sites, so it is not a CLI bypass); residuals
#842/#843 in adjacent passes.

## 3. RAII and exception runtime

**Files inspected:** `compiler/Sema/RaiiLowering.cpp` (`Scope`,
`throwSkipsOwner`, cleanup insertion, `longjmp`/`setjmp`/`throw`/`goto`
handling), `compiler/Sema/CPlusRewriter.cpp` (`lowerExceptionsImpl`),
`runtime/cplus_runtime.c` (exception frame and print-state logic).

**Confirmed defects fixed (all in PR [#853](https://github.com/haseeb-heaven/c-plus/pull/853) `67fe05f6`):**

- [#834](https://github.com/haseeb-heaven/c-plus/issues/834) — a `throw`
  inside a `catch` clause skipped a live owner in the enclosing `try`
  without the EXC-3 diagnostic; `throwSkipsOwner()` now tags `catch` scopes
  distinctly. Regression `exc_throw_in_catch_past_owner`.
- [#835](https://github.com/haseeb-heaven/c-plus/issues/835) — `longjmp`
  out of a live `try` left a stale exception frame; now a compile-time
  rejection (direct and helper-mediated). Regressions
  `exc_longjmp_across_try`, `exc_longjmp_helper_across_try`.
- [#836](https://github.com/haseeb-heaven/c-plus/issues/836) — `try`
  without a `catch` clause silently swallowed the throw; now diagnosed
  (`C+ requires exactly one handler`). Regression `exc_try_without_catch`.

**Found clean:** destructor ordering on `return`/`break`/`continue` inside
`try`/`catch` with nested owners; nested catch/rethrow and explicit releases;
no stale frame on non-throw exit paths (a later `throw` outside any try exits
108); thread-local exception state (4 threads × 200 iterations, no corruption);
re-entrant exceptions; `cplus_exc_print_state`/`cplus_exception_current` pop
on all non-longjmp exits. Valid exception flow under
`--default --sanitize=address,undefined` exits 0 with exact stdout.

**Remaining limitations:** pre-existing `throw_alias` STRICT false positive on
`functionPointerVars_` (1 case); pre-existing `raii_adversarial` 6 goto
cleanup-bypass warnings (no try/catch/longjmp involved); the concurrency
analyzer reports a false positive on the generated
`static __thread cplus_rethrow_exc` slot in multithreaded try/catch programs
(analyzer owns that file). C+ exceptions remain `setjmp`/`longjmp`; no
destructor runs during propagation by definition.

## 4. Bounds and arithmetic

**Files inspected:** `compiler/Sema/StaticBoundsCheck.cpp` (constant
collection/evaluation, VLA extents, subscript chains,
`checkAllocationOverflow`), `compiler/Sema/CPlusRewriter.cpp`
(`instrumentDynamicArrayBounds`, `checkUnprovenPointerDerefs`, VLA lowering),
`compiler/Sema/AstSafetyCheck.cpp` (`maybeRecordCheckedPointer`),
`runtime/cplus_runtime.c` / `runtime/include/cplus/cplus.h` (checked
arithmetic helpers, `cplus_check_bounds`, `cplus_check_ptr_formation`).

**Confirmed defects fixed (all in PR [#860](https://github.com/haseeb-heaven/c-plus/pull/860) `0225d731`):**

- [#832](https://github.com/haseeb-heaven/c-plus/issues/832) — constant
  folding ignored C integer width/signedness (`unsigned char idx = 260`,
  unsigned wrap, negated `ULLONG_MAX`). Replaced with a typed constant
  evaluator; after the fix valid accesses compile and provable OOB still
  rejects with the converted value.
- [#830](https://github.com/haseeb-heaven/c-plus/issues/830) — commuted
  pointer arithmetic (`k + p`) emitted a reversed `CPLUS_PTR_CHECK` and
  invalid C; now emits the reversed-operand guard; OOB traps with exit 101.
- [#831](https://github.com/haseeb-heaven/c-plus/issues/831) — pointer
  `++`/`--` walks escaped the unproven-offset check; both `p += k` and
  prefix/postfix `++`/`--` now reject an unproven-offset dereference.

**Found clean:** multidimensional (constant and dynamic) subscripts trap or
reject correctly; flexible array members; constant-folded and dynamic VLAs;
signed overflow/narrowing/float-int traps verified under `-O3`; unsigned wrap
allowed; allocation-overflow checks; `tests/compiler/bounds_arithmetic` 23/0,
`arithmetic` 24/0, `optimized_traps` 24/0, `compile_time_oob` 8/0.

**Remaining limitations:** three pre-existing `static_bounds_issues`
failures and `pointer_provenance/pos_struct_field_in_bounds` (STRICT release of
a struct field array) stay unchanged from baseline; `p = (k + 1) + p;`
(a nested commuted compound expression) still emits invalid C; very large
unsigned indices clamp to `LONG_MAX` in the diagnostic text.

## 5. ABI and code generation

**Files inspected:** `compiler/Sema/CPlusRewriter.cpp`
(`tryEmitAuto`, `emitClass`, `emitMethodSignature`, `emitMemberLinkage`,
`collectFunctionNames`, `tryEmitMethodCall`),
`compiler/Sema/StlTemplateLowering.cpp` (`lowerFunctionTemplates`,
`substituteTemplateTokens`, `mangleTemplateName`, `instantiateClass`,
`deduceArgType`), `compiler/Driver/Driver.cpp` (`.hp` lowering),
`tests/abi/`.

**Confirmed defects fixed (all in PR [#856](https://github.com/haseeb-heaven/c-plus/pull/856), merged as `0d4a7e07`):**

- [#848](https://github.com/haseeb-heaven/c-plus/issues/848) — template
  monomorphisations had strong external linkage → duplicate symbols across
  TUs; emitted as `static inline`.
- [#849](https://github.com/haseeb-heaven/c-plus/issues/849) —
  function-pointer template type arguments lowered to invalid C declarators;
  now grouped `__typeof__(...)` type-names with balanced argument scanning.
- [#850](https://github.com/haseeb-heaven/c-plus/issues/850) —
  `auto fp = fn;` lowered to `__typeof__(fn) fp = fn;` (invalid
  function-typed variable); now decays to `__typeof__(&fn)` when there is no
  local binding.

Regression suite `tests/abi/codegen_cross_tu/run.sh`: 12 passed / 0 failed
at the PR head vs 0 passed / 9 failed on the pre-fix binary.

**Found clean:** function pointers and callbacks (including C↔C+ mixed
TUs), aggregate arguments/returns (HFA, sret, packed), variadics, packed/nested
structs, `#pragma pack`, `_Alignas`, bit-fields, anonymous unions, flexible
array members, `long double`/`_Complex`, attributes, class layout/method ABI
and cross-TU symbols all matched the `/usr/bin/clang` reference in
LEGACY/DEFAULT/STRICT. ABI layouts 70/70, ABI compat 70/0,
`abi_real_world` 36/0, spec conformance 114 pass / 0 fail / 2 unsupported.

**Remaining limitations:** follow-up issues
[#857](https://github.com/haseeb-heaven/c-plus/issues/857) (templates in `.hp`
headers stripped), [#858](https://github.com/haseeb-heaven/c-plus/issues/858)
(out-of-line methods for `.hp`-declared classes not lowered),
[#859](https://github.com/haseeb-heaven/c-plus/issues/859) (template deduction
from a class-method call). PR #856 merged as `0d4a7e07`; the fixes and the
`tests/abi/codegen_cross_tu/run.sh` regression suite (12/12) are on `develop`.

## 6. Driver and toolchain integrity

**Files inspected:** `compiler/Driver/Driver.cpp` (`runDriver`
compile/link/cleanup paths, `FailureOutputGuard`, backend selection,
sanitizer probes, target selection, environment handling), `tests/cli/`.

**Confirmed defect fixed:**

- [#833](https://github.com/haseeb-heaven/c-plus/issues/833) — failed
  builds left a previous output executable in place (`-o`, default `a.out`,
  `-c`, `-S`, multi-TU partial outputs, `run`, warnings-as-error path). Fixed
  with a RAII output guard armed at `runDriver` start and disarmed only on
  success, inputs excluded. PR [#847](https://github.com/haseeb-heaven/c-plus/pull/847)
  `13e35842`; `tests/compiler/driver_issue_833/run_suite.py` 53 assertions
  (37/16 before fix, 53/0 after).

**Found clean:** STRICT path resolution ignores `CPLUS_CLANG`, `CPLUS_ROOT`,
`CPLUS_INCLUDE`, `CPLUS_RUNTIME_LIB` and non-canonical `CPLUS_CONTRACT_PATH`
(verified with fake backend/root); backend exit code propagates (42 → 42),
crash/exec failure maps to 127 with a diagnostic; temp files removed on
success and failure (`CPLUS_KEEP_TEMP` honoured); sanitizer probes reject
unsupported sanitizers and remove stale output, conflicting sanitizers rejected
early; target selection and WASM `run` rejection; `check` output-free and
`-o src.c` preserved. `tests/cli/clean_stderr_test.sh` PASS.

**Remaining limitations:** `tests/compiler/driver_issue_235/run_suite.py`
7/9 (2 pre-existing `--ld-path` wording mismatches). No claim of complete
driver safety.

## 7. Runtime and standard library

**Files inspected:** `runtime/cplus_runtime.c` (print buffer state machine,
exception print snapshots, allocator live/retired tables, scan helpers, mutex
and TLS primitives), `libc/src/stdlib/*`, `stdlib/*.hp` wrappers
(`arena`, `datastack`, `mempool`, `string`, `vector`, `collections`,
`error`, `thread`, `json`, …).

**Confirmed defects fixed:**

- [#824](https://github.com/haseeb-heaven/c-plus/issues/824) — the
  reconciliation commit dropped the print-buffer guards: nesting past depth 64
  corrupted output and `len + n + 1` size-tag overflow crashed in `memcpy`.
  Fixed in PR [#825](https://github.com/haseeb-heaven/c-plus/pull/825)
  `ab06acca`; `tests/runtime/test_print_buffer_guards.c` wired into
  `run_runtime_tests.sh`, ASan+UBSan clean.
- [#844](https://github.com/haseeb-heaven/c-plus/issues/844) — restored
  `cplus_scan_float_checked` / `double_checked` (NaN/Inf/overflow/trailing text
  now rejected with 111/111/111/109); [#845](https://github.com/haseeb-heaven/c-plus/issues/845)
  — allocator side-table OOM now releases the lock (`trylock=0`); per-thread
  print buffers reclaimed on thread exit (#467 item 3). PR
  [#846](https://github.com/haseeb-heaven/c-plus/pull/846) `14b5f5c8`;
  `tests/runtime/issues_164_166/run_suite.py` 15/0, now wired into
  `tests/run_tests.sh`.
- Standard-library wrapper headers self-contained (PR
  [#804](https://github.com/haseeb-heaven/c-plus/pull/804) `0288c6d5`);
  browser arena reserve sized to the block it carves (PR
  [#806](https://github.com/haseeb-heaven/c-plus/pull/806) `3fea50a4`, WASM
  regression test added); stdlib baseline triage and nullable annotations (PR
  [#801](https://github.com/haseeb-heaven/c-plus/pull/801) `ddc5f057`); public
  memory API docs/examples refreshed (PR
  [#861](https://github.com/haseeb-heaven/c-plus/pull/861) `4fd56706`).

**Found clean:** allocation-size arithmetic checks across `cplus_alloc_array`,
`stdlib_calloc`, string/vector growth, arena/datastack/pool growth; allocator
metadata realloc/free interactions; thread primitives and exception state.

**Remaining limitations:** pre-existing stdlib runners
`tests/stdlib/container_safety/run.sh`, `allocation_failure/run.sh`,
`memory_ownership/run.sh` and `arena/run.sh` were red on the baseline
(`951511a1`) for stale-harness/summary reasons and strict diagnostics, and
were not made green by this campaign; see
[KNOWN_LIMITATIONS.md](KNOWN_LIMITATIONS.md).

## 8. Integration, security and CI integrity

**Files inspected:** `api/_lib/executor.js`, `handler.js`, `contract.js`,
`limits.js`, `artifacts.js`; `tests/safety_qualification/`;
`services/api/test/`; website WASM/playground tests.

**Confirmed defects fixed (PR [#829](https://github.com/haseeb-heaven/c-plus/pull/829) `d1aee679`):**

- [#826](https://github.com/haseeb-heaven/c-plus/issues/826) — a request
  queued behind a timed-out job was abandoned and reported TIMEOUT;
  `restartPending()` now re-posts it on a fresh worker, and each pending entry
  tracks its hosting worker.
- [#827](https://github.com/haseeb-heaven/c-plus/issues/827) — the compiler
  worker inherited host `--input-type=module`, returning 500 on every request;
  fixed with `{ execArgv: [] }`.
- [#828](https://github.com/haseeb-heaven/c-plus/issues/828) — the CI
  anti-weakening baseline omitted CTest, WASI conformance, playground,
  serverless API, rate-limit and examples gates; tokens added to
  `tests/safety_qualification/ci_required.json`.

**Found clean / verified:** the web `examples-e2e` failure in run
`52181143795` was a zero-step macOS runner cancellation and passed on rerun
(attempt 2 success at `90065a69`); the serverless API validation suite
(49 tests) passes in CI and on rerun; `check_ci_policy.py` and
`check_verification_fixtures.py` PASS; no silent skip or assertion-free pass
was found in the cross-cutting scripts inspected. One documentation defect
was fixed: the stale "artifact is returned inline" wording in
`website/index.html` (PR [#802](https://github.com/haseeb-heaven/c-plus/pull/802)).

**Remaining limitations:** on macOS the serverless `sandbox-attacks` test
fails because `CPLUS_API_EXECUTION=sandboxed` has no Linux sandbox on darwin
(190/192 pass; Linux CI covers it) — see [LIMITATIONS.md](../LIMITATIONS.md)
and the qualification matrix. With `CPLUS_API_KEYS` unset the rate-limit
identity comes from the first `x-forwarded-for` hop; the platform's header
normalisation was not tested here. No local pass is claimed for the full
serverless suite under heavy host load.

## Final scorecard

| Subsystem | Status | Tests (post-campaign evidence) | Remaining defects |
| --- | --- | --- | --- |
| Memory safety | PASS for the confirmed set; fail-closed on unknown cases | provenance 25/0; concurrency 58/0; data_race 15/0; ownership_lifetime 94/0; safety_audit_reproducers 51/0; scanf_format 23/23; #815 probes 18/18 | #842, #843 (cross-pass name-keyed); loop `break`/`continue` may-freed; memory dataflow and full borrow intervals unsupported; stale cross-TU handle UNSUPPORTED-BY-DESIGN; static lockset races only |
| Ownership | PASS after #837 fix | ownership_contracts 8/0; ownership_summary 13/0; ownership_lifetime 94/0; libc_contract_matrix 29/0; strict fail-closed 49 PASS | by-value struct pointer fields NOT ESTABLISHED; dereferenced callback summary gap; stale contract map after detected swap |
| RAII / exceptions | PASS after #834–#836 | spec 118/0 (s07 14/0); raii_cleanup 50/0; auto_runtime 9/0; core 163/0; runtime 13/13; ASan+UBSan valid flow PASS | 1 pre-existing `throw_alias` STRICT FP; 6 `raii_adversarial` goto warnings; race FP on generated `__thread cplus_rethrow_exc` |
| Bounds / arithmetic | PASS after #830–#832 | bounds_arithmetic 23/0; arithmetic 24/0; optimized_traps 24/0; compile_time_oob 8/0; run_tests 370/0 | 3 pre-existing `static_bounds_issues` failures; `pos_struct_field_in_bounds` STRICT failure; `(k + 1) + p` nested commuted guard; huge index clamps in diagnostic |
| ABI / codegen | PASS after #848–#850 (PR #856 merged as `0d4a7e07`) | codegen_cross_tu 12/12 on develop (0/9 on baseline); abi_real_world 36/0; abi layouts 70/70; abi compat 70/0; spec 118/0/2 unsupported | #857, #858, #859 open; Windows runtime ABI NOT_TESTED |
| Driver / toolchain | PASS after #833 | driver_issue_833 53/53 (37/16 on baseline); driver_issue_245 11/11; clean_stderr PASS; run_tests 370/0 | driver_issue_235 7/9 (2 pre-existing `--ld-path` wording mismatches) |
| Runtime / stdlib | PASS after #824/#844/#845 | runtime suite 13/13; issues_164_166 15/0; stdlib 114/0; ASan+UBSan clean; WASM bundle current | pre-existing failing `container_safety`, `allocation_failure`, `memory_ownership`, `arena` stdlib runners; no claim for untested modules |
| Integration / security | PASS after #826–#828 | serverless API 49/49 (CI); qualification gates PASS=19 / FAIL=1 / UNSUPPORTED=1 / UNAVAILABLE=2 on macOS; check_ci_policy PASS; examples gate green on rerun | darwin sandbox test FAIL (Linux CI only); rate-limit identity depends on proxy header; no Windows/local runtime claim |

Legend: **PASS** means the named suites exited 0 on the stated host and
commit; it is not a statement that the subsystem is free of all defects.
**FAIL** marks a confirmed defect in the audit baseline (fixed unless stated
otherwise). **NOT ESTABLISHED** / **UNSUPPORTED** / **UNAVAILABLE** are never
counted as passes. Reproducible commands, baseline vs post numbers and
DEFAULT/LEGACY/STRICT coverage are in
[SAFETY_QUALIFICATION_MATRIX.md](SAFETY_QUALIFICATION_MATRIX.md).
