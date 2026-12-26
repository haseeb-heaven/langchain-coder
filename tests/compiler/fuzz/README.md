# Compiler fuzzing (issues #292 and #409)

The bounded fuzzing gate is one command:

```sh
CPLUS_BIN="$PWD/build/c+" \
FUZZ_BIN="$PWD/build/cplus_frontend_fuzz" \
TYPE_FUZZ_BIN="$PWD/build/cplus_typechecker_fuzz" \
SAN_FUZZ_BIN="$PWD/build-fuzz-asan/cplus_frontend_fuzz" \
sh tests/compiler/fuzz/run_ci.sh
```

It is deterministic (fixed seeds, fixed case and iteration counts, no
wall-clock cut-off for the verdicts), bounded (per-input and per-process
timeouts, fixed iteration budgets), and fails only on a real oracle
disagreement, an invariant violation, or a corpus regression.

## Harnesses

| Harness | Kind | What it exercises |
|---|---|---|
| `fuzz.py` | black-box differential | generated legacy-C programs: `c+ --legacy-c` vs the host C compiler (compile outcome, stdout, exit status) |
| `frontend_fuzz.cpp` → `cplus_frontend_fuzz` | in-process invariant | lexer, the lowering pipeline (rewrite → bounds → non-null → RAII → exceptions), isolated `bounds`, `nonnull`, `raii`, `exceptions` targets and the `helpers` declaration invariant |
| `typechecker_fuzz.cpp` → `cplus_typechecker_fuzz` | in-process Clang-AST invariant | `TypeChecker::run()` classification and resource-destructor rule over generated annotation fixtures |
| `semantic_fuzz.py` | black-box semantic oracle | `AstSafetyCheck`, RAII/ownership, nullability, static bounds, exception lowering/runtime, cross-TU ownership summaries and ABI manifests, plus C+ type rules |
| `sanitizer_fuzz.py` | sanitizer oracle | generated well-defined C+ programs under `--sanitize=address,undefined`, platform support probes, ASan negative control, optional ASan/UBSan-instrumented compiler run |
| `check_corpus.sh` | retained corpus replay | every file under `corpus/` must terminate with the compiler's own verdict (0 or 1) |
| `inject_defects.py` | mutation test (not in CI) | patches one compiler pass, rebuilds, asserts the owning harness fails, restores the file |

## Coverage matrix

Every oracle is **sound**: a `reject` case contains a definite, documented
safety/type violation; an `accept` case is constructed to be well-defined with
no undefined C behaviour used as a differential oracle; a `build_run` case has
an exact expected stdout.

| Subsystem | Harness / target | Oracle | Injected defect detected | CI budget |
|---|---|---|---|---|
| Lexer / token stream | `frontend_fuzz` target `lexer` | byte coverage, spelling, offsets, line/column, EOF, per-input timeout | `CPlusLexer.cpp` EOF offset off-by-one → `FUZZ-INVARIANT-VIOLATION target=lexer invariant=coverage` | 1000 iterations/seed 1 |
| Lowering pipeline | `frontend_fuzz` targets `pipeline`, `pipeline-strict` | determinism, no silent drop, cleanup/exception marker idempotence, LEGACY never inserts exception scaffolding | `RaiiLowering.cpp` extra `_drop(&...)` → `FUZZ-INVARIANT-VIOLATION` | 1000 each |
| Runtime helper declarations | `frontend_fuzz` target `helpers` | deterministic lowering; every referenced C+ runtime helper has an `extern` declaration; LEGACY mode references no C+ safety helper | declaration / legacy-helper invariant violation (no injected defect; checked on every corpus mutation) | 1000 iterations |
| Nullability | `frontend_fuzz` target `nonnull`; `semantic_fuzz --subsystems nullability` | non-null diagnostic determinism; NULL assigned/arg/return rejected; `CPLUS_NULLABLE` and valid pointers accepted | `NonNullCheck.cpp` body disabled → semantic `nullability` case accepts a forbidden NULL write | 1000 + 12 cases |
| Static bounds | `frontend_fuzz` target `bounds`; `semantic_fuzz --subsystems static-bounds` | bounds diagnostic determinism; constant/negative/loop/struct-field/matrix OOB rejected; in-bounds and matrix in-bounds accepted | `StaticBoundsCheck.cpp` emits a diagnostic every second call → `FUZZ-INVARIANT-VIOLATION target=bounds invariant=determinism` (note: disabling `StaticBoundsCheck` outright is still caught by `AstSafetyCheck`'s duplicate bounds check, so the defect is injected as nondeterminism) | 1000 + 12 cases |
| RAII / ownership | `frontend_fuzz` target `raii` (determinism, no cleanup without owner syntax, idempotence); `semantic_fuzz --subsystems raii-ownership` | use-after-drop, double drop, goto/throw cleanup bypass, move-after-drop, out-parameter escape and non-heap release rejected; scope cleanup stdout exact | `RaiiLowering.cpp` returns input → runtime `raii-scope-cleanup-order` fails its exact stdout | 1000 + 12 cases |
| Exception lowering | `frontend_fuzz` target `exceptions` (no-op without syntax, determinism, marker idempotence); `semantic_fuzz --subsystems exceptions` | try/throw/catch runtime stdout exact; throw from a callee caught in the caller; throw over live resource rejected | `lowerExceptionsImpl` returns source → exception runtime case fails to build/run | 1000 + 12 cases |
| Type checking | `cplus_typechecker_fuzz`; `semantic_fuzz --subsystems types` | registry classification matches exact `cplus_class`/`cplus_resource` annotations; resource without destructor yields exactly one diagnostic; determinism; CLI rejects resource-without-destructor, constant overflow/narrowing/div-by-zero and accepts resource-with-destructor and defined unsigned wrap | `TypeChecker.cpp` destructor rule disabled → `invariant=destructor-rule` | 400 iterations + 12 cases |
| AST safety (`AstSafetyCheck`) | `semantic_fuzz --subsystems ast-safety` | use-after-free, double free (including aliased pointers), invalid free, heap out-of-bounds rejected; in-bounds/free accepted | `checkAstSafety` early-returns → `ast-safety` use-after-free accepted | 12 cases |
| Cross-TU analysis | `semantic_fuzz --subsystems cross-tu` | compiled `.o` + `.cplus-summary` sidecar: UAF/double-free/leak rejected, borrow+release accepted; ABI manifest and parameter-type mismatch rejected, match accepted; sibling-source summary UAF/leak rejected; function pointers passed to and returned from another TU run with exact stdout, and a mismatched function-pointer parameter is rejected | `writeOwnershipSummarySidecar` no-op → cross-TU UAF consumer accepted | 12 cases |
| Templates | `semantic_fuzz --subsystems templates` | `template <typename T>` struct, class (constructor + methods), function template, value copy and drop-member RAII instantiate across types and produce exact stdout; unknown type argument and missing field are rejected | template instantiation dropped → `templates` build/run case fails | 12 cases |
| Optimizer equivalence | `semantic_fuzz --subsystems optimizer` | the same well-defined program built with `--debug` (`-O0`) and `--release` (`-O2`) must both produce the exact stdout and agree with each other (checked arithmetic, bounds loop, struct pointer, RAII, exceptions, template, pointer formation, unsigned wrap) | `-O2`-only divergence → `build_run_opts` reports `optimizer disagreement` | 12 cases |
| Concurrency | `semantic_fuzz --subsystems concurrency`; `sanitizer_fuzz.py` TSan layer | unsynchronised shared writes (plain and `volatile`), lock held on return, lock-order inversion, worker stack borrow and shared-ownership double release rejected; locked/atomic workers build and print exact count, early-return-unlock and distinct-heap workers accepted; TSan runtime cases clean with a race negative control | race report disabled → unsafe case accepted | 12 cases + 2 TSan runtime |
| Legacy-C differential | `fuzz.py` | compile outcome, stdout and exit status vs host compiler; mismatch must reproduce | `Driver.cpp` legacy mode rewrites `1`→`2` → `FUZZ_STRICT: 12 reproducible mismatch(es)` | 3 seeds × 60 cases |
| Mutation through driver | `semantic_fuzz --mutations 30` | no crash/hang, exit in {0,1}, diagnostics deterministic across two runs | exercised by the driver-level defects above | 30 mutations |
| Sanitizers | `sanitizer_fuzz.py` | generated well-defined programs build/run clean with ASan+UBSan and no banner; ASan negative control must be DETECTED; TSan runtime cases must run clean and a legacy-C race control must be DETECTED; optional sanitized compiler run | negative controls (ASan heap overflow, TSan data race) must report | 4 runtime + 2 thread cases + 3 targets × 150 iterations |
| Retained corpora | `check_corpus.sh`, `semantic_fuzz --replay-corpus semantic_corpus` | old hang corpus terminates; 40 semantic regressions keep their exact verdicts | injected defects above fail their replay oracles | 2 + 40 files |

## Reproduce

```sh
# build the three harness binaries
cmake --build build --target c+ cplus_frontend_fuzz cplus_typechecker_fuzz --parallel 2

# optional compiler-side ASan/UBSan build (separate tree)
PREFIX="$(brew --prefix llvm)"   # Linux: use the LLVM/Clang CMake dirs from the main build
cmake -S . -B build-fuzz-asan -G Ninja \
  -DLLVM_DIR="$PREFIX/lib/cmake/llvm" -DClang_DIR="$PREFIX/lib/cmake/clang" \
  -DCPLUS_SANITIZE_FUZZ=ON
cmake --build build-fuzz-asan --target cplus_frontend_fuzz --parallel 2

# full gate
CPLUS_BIN="$PWD/build/c+" \
FUZZ_BIN="$PWD/build/cplus_frontend_fuzz" \
TYPE_FUZZ_BIN="$PWD/build/cplus_typechecker_fuzz" \
SAN_FUZZ_BIN="$PWD/build-fuzz-asan/cplus_frontend_fuzz" \
sh tests/compiler/fuzz/run_ci.sh

# individual harnesses
python3 tests/compiler/fuzz/semantic_fuzz.py --cases 12 --seed 0x5EED1234 --strict
python3 tests/compiler/fuzz/semantic_fuzz.py --subsystems types --cases 6 --strict
python3 tests/compiler/fuzz/semantic_fuzz.py \
  --replay-corpus tests/compiler/fuzz/semantic_corpus --strict
python3 tests/compiler/fuzz/sanitizer_fuzz.py --cases 4 --strict
./build/cplus_frontend_fuzz --target raii \
  --corpus tests/compiler/fuzz/seeds --corpus tests/compiler/fuzz/corpus \
  --iterations 1000 --seed 1 --max-seconds 100000 --input-timeout 5
./build/cplus_frontend_fuzz --target helpers \
  --corpus tests/compiler/fuzz/seeds --corpus tests/compiler/fuzz/corpus \
  --iterations 1000 --seed 1 --max-seconds 100000 --input-timeout 5
./build/cplus_typechecker_fuzz --corpus tests/compiler/fuzz/typechecker_seeds \
  --iterations 400 --seed 1 --max-seconds 100000

# defect-injection evidence (rebuilds per defect; not part of the CI gate)
python3 tests/compiler/fuzz/inject_defects.py --build build
```

A failure artifact under `results/.../failures/<subsystem>/<case>/` contains
the source files, `case.json` with the case seed and replay command, and the
minimized source when `--minimize` is enabled.  The mutation stage leaves the
failing input under `results/semantic/work/mutation/` with `failure.txt`.

## Determinism and bounds

* Seeds are fixed: `0x5EED1234 0xC0FFEE 0x1BADB002` for the legacy
  differential fuzzer; `0x5EED1234` for semantic cases and mutations; seed `1`
  for in-process targets.  Case generation is a pure function of the seed,
  subsystem and case index (`random.Random`, never `hash()` or the clock).
* Every check action runs twice and compares diagnostic signatures; the
  in-process targets run the pass twice and compare lowered text/diagnostics.
* Per-input protection: frontend harness `--input-timeout` (default 5 s,
  SIGALRM), Python harnesses use `subprocess` timeouts (25 s driver, 30 s
  builds), `check_corpus.sh` uses its background watchdog.
* Compiler-side sanitized runs use `ASAN_OPTIONS=detect_leaks=0:abort_on_error=1`
  and `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`.

## Platform support (honest recording)

`sanitizer_fuzz.py` probes each sanitizer against the host Clang and records
the result in `results/sanitizers/summary.json`:

* On macOS arm64 (local and CI): `address`, `undefined`, `address+undefined`,
  `thread` and `leak` probes compile and run cleanly; `memory` is **UNSUPPORTED**
  (`clang: error: unsupported option '-fsanitize=memory' for target
  'arm64-apple-darwin27.2.0'`).
* If the `address+undefined` probe is UNSUPPORTED, the runtime sanitizer cases
  are recorded as UNSUPPORTED with the probe reason and are not counted as
  passes.  A missing sanitized compiler binary is recorded as UNSUPPORTED in
  the gate output (the main CI job builds it).
* If the ASan negative control is not detected, that is a FAIL, not a silent
  pass.

## Remaining untested paths (not claimed)

* **Clang backend codegen/optimisation.** C+ lowers to C and hands it to the
  host Clang driver.  The differential fuzzer compares against the same
  backend family, so a bug shared with Clang is invisible, and generated
  semantic programs are not exhaustively checked for backend miscompiles.
* **Arbitrary C+ program semantics beyond the generated shapes.** The
  semantic generator covers documented violation families and their positive
  controls, not the full grammar.  Mutation testing exercises arbitrary
  malformed input for crash/hang/determinism only, not semantic correctness.
* **Cross-TU interprocedural control flow.** Ownership summaries are
  straight-line effects; effects inside conditionals, loops, function
  pointers across TUs, or libraries without a sidecar remain unproven (and are
  disclosed as UNKNOWN by the compiler).
* **Remaining shape gaps.** Templates are exercised for struct/class/function
  instantiation, drop members and two invalid forms; partial/variadic
  specialisation, template-template and non-type parameters and the policy
  matrix of `vector<T, policy>` are covered by dedicated tests, not by the
  generated fuzzer. Concurrency covers the documented compile-time race
  diagnostics plus two clean TSan runtime shapes and a race control; it is not
  a race-freedom proof for arbitrary programs. Optimizer equivalence compares
  `--debug` (-O0) and `--release` (-O2) observable behaviour on the generated
  shape set only; it does not enumerate optimizer passes. Cross-TU function
  pointers cover pass/return/mismatch, not callbacks that free through an
  opaquely resolved pointer. Regions, MSan, and Windows builds remain outside
  this harness.
* **Conditional and `realloc` ownership flows** are now diagnosed: `if (cond)
  free(p);` returning with `p` unreleased reports `possible memory leak`
  (advisory in DEFAULT, error in STRICT), and a `q = realloc(p, ...);` result
  whose old pointer is still read or released is rejected with
  `superseded by realloc`.  The ownership/lifetime suite pins both families,
  including the checked-failure positives; a checked `realloc` branch where
  the old pointer is used only on the failure path stays accepted.  The
  generated semantic fuzzer still treats these shapes as optional coverage
  rather than an oracle.
* **Release through a cross-TU function-pointer callback** is also accepted:
  a consumer that calls `run_cb(release_it, p)` (with `run_cb(void (*cb)(void *),
  void *)` defined in another TU and `release_it` calling `free(p)`) and then
  dereferences `p` passes the strict cross-TU check.  The harness does not
  assert a reject for this shape until the front end reports an effect summary
  for indirect calls.
* **Known unsupported/uncovered verification paths:** Frama-C Eva rows cover
  single-TU programs only; exception lowering, the live-allocation side table,
  pointer arithmetic inside callees with unknown lengths, and logging/print/
  scan entry points remain outside the Eva model and are recorded as
  UNSUPPORTED or as proof boundaries in `tests/verification/README.md`. The
  `sanitizer_fuzz.py` probe records MSan as UNSUPPORTED on macOS arm64.
* **LeakSanitizer effectiveness on macOS** is only probed by a clean run; a
  genuine leak report on macOS is not used as an oracle (the probe records
  compile/run support, not leak detection).
* **Defect injection is a local evidence script**, not a CI step, because it
  rebuilds the compiler once per mutation.

## Retained regressions

`corpus/` (termination contract, replayed by `cplus_fuzz_corpus`):

* `corpus/unterminated-function-body.cp` — truncated function body made
  `checkStaticBounds` iterate past EOF.  Seed: original #292 report.
* `corpus/unterminated-comment-in-try.cp` — unterminated comment inside `try`
  read past the token stream after the first fix.  Seed: original #292 report.

`semantic_corpus/` (exact verdicts, replayed by `semantic_fuzz.py
--replay-corpus`, each manifest records its `seed`):

| Manifest | Subsystem | Expected |
|---|---|---|
| `ast-safety-use-after-free.json` | ast-safety | reject `use-after-free` |
| `ast-safety-heap-in-bounds.json` | ast-safety | accept |
| `raii-use-after-drop.json` | raii-ownership | reject `use-after-destroy` |
| `raii-double-drop.json` | raii-ownership | reject `explicitly dropped more than once` |
| `raii-scope-cleanup-order.json` | raii-ownership | run: `D2\nEND\nD1\n` |
| `nullability-assign-null.json` | nullability | reject `null constant assigned` |
| `nullability-annotated-nullable.json` | nullability | accept |
| `bounds-constant-oob.json` | static-bounds | reject `outside the bounds` |
| `bounds-in-bounds.json` | static-bounds | accept |
| `exceptions-catch-runtime.json` | exceptions | run: `before\ncaught 1 boom\ndone\n` |
| `exceptions-cleanup-bypass.json` | exceptions | reject `bypasses C+ cleanup` |
| `cross-tu-use-after-free.json` | cross-tu | reject `use-after-free` |
| `cross-tu-borrow-ok.json` | cross-tu | accept |
| `cross-tu-abi-mismatch.json` | cross-tu | reject `CPLUS-ABI` |
| `cross-tu-fnptr-param-ok.json` | cross-tu | run: `30\n` (callback across TUs) |
| `cross-tu-fnptr-return-ok.json` | cross-tu | run: `12\n` (returned function pointer) |
| `cross-tu-fnptr-mismatch.json` | cross-tu | reject mismatched function-pointer parameter |
| `templates-struct-ok.json` | templates | run: `5\n` |
| `templates-template-drop.json` | templates | run: `peek 5\ndrop 5\ndrops 1\n` |
| `templates-unknown-type-arg.json` | templates | reject unknown type argument |
| `optimizer-raii-scope.json` | optimizer | `--debug` and `--release` both print the exact scope cleanup output |
| `optimizer-checked-arith.json` | optimizer | `--debug` and `--release` both print the exact arithmetic result |
| `concurrency-shared-global.json` | concurrency | reject unsynchronised shared global |
| `concurrency-safe-locked.json` | concurrency | run: `2\n` |
| `concurrency-safe-atomic.json` | concurrency | run: `2\n` |

Seeds used in CI for generated cases are printed in `results/.../summary.json`
and per case in each failure's `case.json`; they are derived from the fixed
base seed (`0x5EED1234`) and the subsystem index so any failed case is
reproducible byte-for-byte.

## Files

```
fuzz.py                 legacy-C differential fuzzer
frontend_fuzz.cpp       in-process lexer/pipeline/bounds/nonnull/raii/exceptions targets
typechecker_fuzz.cpp    in-process Clang-AST TypeChecker target
semantic_fuzz.py        deterministic semantic oracle fuzzer + corpus replay + mutation stage
sanitizer_fuzz.py       ASan/UBSan runtime oracle + platform probes + optional sanitized compiler run
inject_defects.py       mutation test proving each harness detects injected defects
run_ci.sh               bounded deterministic gate
check_corpus.sh         replay corpus/ termination contract
seeds/                  valid/mixed C+ programs used as mutation seeds
typechecker_seeds/      annotation fixtures for TypeChecker
corpus/                 inputs that once hung or crashed the compiler
semantic_corpus/        JSON manifests with per-case seeds and exact verdicts
```
