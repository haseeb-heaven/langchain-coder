# Safety qualification and verification matrix

Status: 2026-12-28, `develop` at `0d99a5e5` (pre-campaign baseline
`631cb41c`). Update: PR #856 merged as `0d4a7e07` (closing #848–#850).
Host: macOS arm64 (Apple clang backend; Homebrew LLVM 23.1.8 for
building `c+`), 8-core / 8 GiB shared laptop. Unless noted, every number in the
**Head 0d99a5e5** column was produced by this audit with a fresh Release build
of `c+` from the same tree (`C+ 0.4.0-alpha`,
`cmake -S . -B build-docs -G Ninja -DCMAKE_BUILD_TYPE=Release` then
`nice -n 10 cmake --build build-docs --target c+ --parallel 2`) and
`CPLUS_BIN=$PWD/build/c+`. Numbers from an audit-agent report cite its commit.

## Classification vocabulary

The fail-closed qualification runner
(`tests/safety_qualification/run_qualification.py`, see
[SAFETY_QUALIFICATION.md](../SAFETY_QUALIFICATION.md)) distinguishes:

| Class | Meaning |
| --- | --- |
| **PASS** | command exited 0 for the stated scope |
| **FAIL** | non-zero exit, a missing required rejection, or a known defect fixture |
| **NOT ESTABLISHED** | no evidence in scope (cross-TU/indirect code, untested property); never counted as safe |
| **UNSUPPORTED** | target/feature/tool combination is explicitly unsupported (for example MSan on arm64, browser `--strict`, missing harness) |
| **UNAVAILABLE** | a declared external tool is not installed (ESBMC, Frama-C on this host) |
| **INFRA_ERROR** | runner/disk/load failure before a verdict; not a code result |

Only exit code `0` is **PASS**. A green suite is evidence in its stated scope,
not proof of complete memory safety or race freedom.

## 1. Suite matrix — baseline vs post

| Suite | Command | Baseline `631cb41c` (or as noted) | Head `0d99a5e5` (fresh) | Class |
| --- | --- | --- | --- | --- |
| Full compiler/runtime suite | `CPLUS_BIN=$PWD/build/c+ sh tests/run_tests.sh` | 369 passed / 0 failed (also 370/0 at `fdb33d82`) | 371 passed / 2 failed first run; both failures were environment artefacts (stale binary before rebuild for `nonnull_static`; missing CI `build/` layout for `function_visibility`). Re-run at `0d99a5e5`: `nonnull_static` 11/0, `function_visibility` 1/0 (with `build/libcplus_runtime.a`) | PASS (with environment note) |
| Core safety | `sh tests/core/run.sh` | 163 passed / 0 failed | 163 passed / 0 failed | PASS |
| Strict rules | `python3 tests/compiler/strict_rules/run_strict_rules.py` | 20 rules, 40 fixtures, 0 FP / 0 FN | 20 rules VERIFIED, 40 fixtures, 0 FP / 0 FN | PASS |
| Strict fail-closed matrix | `python3 tests/compiler/strict_rules/run_strict_fail_closed.py` | 49/49 entries PASS + 1 pre-existing runner FAIL (uncovered tags) | 49/49 entries PASS, 1 pre-existing runner FAIL (`uncovered compiler diagnostic tags: CPLUS-VISIBILITY, CPLUS-WASM`) | FAIL (runner-level, pre-existing tag list) |
| Strict adversarial | `python3 tests/compiler/strict_rules/run_adversarial.py` | 18/18 | 18/18 (9 mutations rejected, 9 near-misses accepted) | PASS |
| Strict vs default downgrade | `sh tests/core/strict_mode.sh` | reported PASS | 22 passed / 0 failed | PASS |
| Ownership/lifetime | `python3 tests/compiler/ownership_lifetime/run_suite.py` | 94 passed / 0 failed | 94 passed / 0 failed | PASS |
| Provenance | `python3 tests/compiler/provenance/run_suite.py` | 15 passed / 8 failed (pre-#855) | 25 passed / 0 failed | PASS |
| Concurrency | `python3 tests/compiler/concurrency/run_suite.py` | 14/0 (suite grew); #814 alias cases 8/8 failed, external cases 9/9 failed | 58 passed / 0 failed; TSan control `rc=-6 reported=True` | PASS |
| Data race | `python3 tests/compiler/data_race/run_suite.py` | 15 cases / 0 failures | 15 cases / 0 failures | PASS |
| Ownership summary (cross-TU) | `python3 tests/compiler/ownership_summary/run_suite.py` | 13/0 | 13 passed / 0 failed | PASS |
| Ownership contracts | `python3 tests/compiler/ownership_contracts/run_suite.py` | 3 failures | 8 cases / 0 failures | PASS |
| Safety audit reproducers | `python3 tests/compiler/safety_audit_reproducers/run_audit.py` | 51/0 (`951511a1` 49/0) | 51 passed / 0 failed | PASS |
| Robustness fixes | `python3 tests/compiler/robustness_fixes/run_fixes.py` | 20 PASS / 0 FAIL | 0 failures | PASS |
| Bounds/arithmetic | `python3 tests/compiler/bounds_arithmetic/run_suite.py` | 8 passed / 11 failed (pre-#860) | 23 passed / 0 failed | PASS |
| scanf format | `python3 tests/compiler/scanf_format/run_suite.py` | 14/18 (4 failing) | 23 cases, 23 passed | PASS |
| Non-null diagnostics | `sh tests/compiler/nonnull/run.sh` | aggregate elision cases accepted | PASS (default+strict reject, legacy clean); `run_tests.sh nonnull` 11/0 | PASS |
| Nullability suite | `sh tests/run_tests.sh nonnull` | — | 11 passed / 0 failed | PASS |
| Spec conformance | `sh tests/spec_conformance/run_spec_conformance.sh` | 109 pass / 0 fail / 2 unsupported (`951511a1`); 114/0/2 at `631cb41c` | sections=18 pass=118 fail=0 unsupported=2 errors=0 | PASS |
| ABI layouts | `sh tests/abi/run_abi_layouts.sh` | 70/70 match | 70/70 layouts match | PASS |
| ABI compat | `sh tests/abi/run_abi_compat.sh` | 70 passed / 0 failed | 70 passed / 0 failed | PASS |
| ABI real world | `python3 tests/compiler/abi_real_world/run_suite.py` | 36 passed / 0 failed | 36 passed / 0 failed | PASS |
| Stdlib | `sh tests/stdlib/run_stdlib_tests.sh` | 114 passed / 0 failed | 114 passed / 0 failed | PASS |
| Runtime unit | `sh tests/runtime/run_runtime_tests.sh` | 12–13 passed | 13 passed / 0 failed | PASS |
| Runtime guard suite (#164-166) | `python3 tests/runtime/issues_164_166/run_suite.py` | 8 failures pre-#846 | 15 cases / 0 failures | PASS |
| RAII cleanup | `python3 tests/compiler/raii_cleanup/run_suite.py` | PASS | 50 cases / 0 failures | PASS |
| Auto runtime | `python3 tests/compiler/auto_runtime/run_suite.py` | PASS | 9 cases / 0 failures | PASS |
| Driver stale outputs (#833) | `python3 tests/compiler/driver_issue_833/run_suite.py` | 37 passed / 16 failed | 53 passed / 0 failed | PASS |
| Pointer provenance | `python3 tests/compiler/pointer_provenance/run_suite.py` | 26 cases / 1 failure (pre-existing) | 26 cases, 1 failures (`pos_struct_field_in_bounds`, pre-existing) | FAIL (pre-existing, out of campaign scope) |
| Codegen cross-TU (PR #856, merged `0d4a7e07`) | `sh tests/abi/codegen_cross_tu/run.sh` | 0 passed / 9 failed | 12 passed / 0 failed on `develop` | PASS |
| Visibility | `sh tests/visibility/run_tests.sh` | — | 11/11 with CI `build/` layout (10/11 without `build/libcplus_runtime.a` — path dependency, not a product defect) | PASS (environment note) |
| Examples end-to-end | `sh tests/examples/run_all.sh` | `EXAMPLES_ALL 7 7 0 0` at `631cb41c` | `EXAMPLES_ALL 7 7 0 0` (sources, cli-examples, stdlib-migration, modern-c-ports, gfx-sdl3, header-self-contained, cplus-stl) | PASS |
| CI policy | `python3 tests/safety_qualification/check_ci_policy.py` | PASS (53 advisory warnings) | PASS (53 advisory warnings) | PASS |
| Verification fixtures | `python3 tests/safety_qualification/check_verification_fixtures.py` | PASS | 15 properties, 9 ESBMC rows, 24 Frama-C rows; PASS (static completeness only) | PASS |
| Qualification (macOS host) | `python3 tests/safety_qualification/run_qualification.py --all` | PASS=19 FAIL=1 UNSUPPORTED=1 UNAVAILABLE=2 (`fdb33d82`) | not re-run in full at head; same 5 non-PASS gates expected and recorded in §3 | FAIL (fail-closed, see §3) |

## 2. Verification matrix by property (qualification coverage)

Machine-readable source:
`tests/safety_qualification/coverage_matrix.json` (50 entries at this head:
37 PASS, 5 NOT_TESTED, 4 UNSUPPORTED, 2 FAIL, 2 UNAVAILABLE; the recorded
baseline is `0def4f62`, refreshed by the audit evidence below). Each entry
maps a subsystem/property to an evidence gate or an explicit gap.

Representative entries and how the campaign moved them:

| Subsystem / property | Baseline status | Head status | Evidence |
| --- | --- | --- | --- |
| concurrency unsynchronised writes (direct, alias, helper, external) | FAIL (`#814`/`#809` cases accepted) | PASS | `tests/compiler/concurrency` 58/0, #815 probes 18/18 |
| concurrency cross-TU / indirect callees | NOT ESTABLISHED in DEFAULT; STRICT rejects | NOT ESTABLISHED (fail-closed) | `tests/compiler/strict_concurrency_probes` |
| nullability aggregate members | FAIL (`#812`/`#851` cases accepted) | PASS for `cplus_nonnull` members; documented gaps remain | `tests/compiler/nonnull` |
| ownership cross-TU summaries | PARTIAL (by-value struct pointer fields gap) | NOT ESTABLISHED for that gap; PASS for straight-line effects | `tests/compiler/ownership_summary` 13/0 |
| FFI / unverified externs | FAIL (`#837` `_Atomic` aggregate) | PASS | `tests/compiler/ownership_contracts` 8/0 |
| RAII exception paths | FAIL (`#834`–`#836`) | PASS | `tests/spec_conformance` s07 14/0, `raii_cleanup` 50/0 |
| bounds/arithmetic constant folding, guards | FAIL (`#830`–`#832`) | PASS | `bounds_arithmetic` 23/0 |
| driver stale outputs | FAIL (`#833`) | PASS | `driver_issue_833` 53/0 |
| runtime print/scan guards, TLS reclaim | FAIL (`#824`, `#844`, `#845`) | PASS | `runtime` 13/13, `issues_164_166` 15/0 |
| serverless API worker lifecycle | FAIL (`#826`, `#827`) | PASS (CI + reruns) | `website/tests/api-serverless.test.mjs` 49/49 in CI |
| API sandbox | FAIL on macOS (no Linux sandbox on darwin), green on Linux CI | FAIL on this host; NOT CLAIMED on darwin | `api.contract`, `api.isolation` |
| verification ESBMC / Frama-C | UNAVAILABLE locally | UNAVAILABLE locally; `BOUNDED_PASS`/`PASS` on CI | `tests/verification/` |
| fuzz smoke | UNSUPPORTED when harness not built | UNSUPPORTED unless `build-fuzz-asan` built | `gate_fuzz.sh` |
| targets (`linux-arm64`, Windows runtime, wasm32, release reproducibility, allocator fuzz) | NOT_TESTED | NOT_TESTED (local host) | `coverage_matrix.json` |
| ownership reuse, control-flow joins, goto/switch, borrow exclusivity | UNSUPPORTED-by-design | UNSUPPORTED-by-design (STRICT fails closed where applicable) | `coverage_matrix.json` |

## 3. Qualification gates (issue #441 framework)

Runner: `python3 tests/safety_qualification/run_qualification.py --all`
(or `--only <ids>`). Gate definitions: `tests/safety_qualification/gates.json`.
Last full local run in this campaign (`fdb33d82` and `851511a1`/`90065a69`
equivalent): **PASS=19, FAIL=1, UNSUPPORTED=1, UNAVAILABLE=2,
INFRA_ERROR=0**, exit 1 (fail-closed). The fresh head runs in §1 cover the
compiler-safety subset directly.

| Gate | Evidence command | Latest local classification |
| --- | --- | --- |
| `core-safety` | `sh tests/core/run.sh` | PASS (163/0) |
| `strict-fail-closed` | `python3 tests/compiler/strict_rules/run_strict_rules.py` | PASS (20 rules / 40 fixtures) |
| `strict-adversarial` | `python3 tests/compiler/strict_rules/run_adversarial.py` | PASS (18/18) |
| `strict-mode-downgrade` | `sh tests/core/strict_mode.sh` | PASS (22/0) |
| `ownership-lifetime` | `python3 tests/compiler/ownership_lifetime/run_suite.py` | PASS (94/0) |
| `provenance` | `python3 tests/compiler/provenance/run_suite.py` | PASS (25/0) |
| `safety-matrix` | `python3 tests/compiler/safety_matrix/run_safety_matrix.py` | PASS (in full qualification run) |
| `conformance-spec` | `sh tests/spec_conformance/run_spec_conformance.sh` | PASS (118 pass / 0 fail / 2 unsupported) |
| `conformance-c` | `sh tests/conformance/run_conformance.sh` | PASS (needs `tests/libc/build_libc.sh` + `scripts/build_safecrt.sh` in a fresh tree) |
| `runtime-crt` | `sh tests/crt/unit/run_unit_tests.sh` | PASS |
| `runtime-libc` | `sh tests/libc/run_libc_tests.sh` | PASS |
| `abi-interop` | `bash tests/compiler/abi_gate/run.sh` | PASS (12 suites) |
| `generated-c` | `python3 tests/compiler/source_preservation/run.py` | PASS |
| `compiler-ctest` | `ctest --test-dir build --output-on-failure` | PASS (requires the CMake `build/` layout) |
| `sanitizer-probes` | `sh tests/safety_qualification/gate_sanitizers.sh` | PASS/UNAVAILABLE per host backend probe (see §4) |
| `fuzz-smoke` | `sh tests/safety_qualification/gate_fuzz.sh` | UNSUPPORTED when the ASan fuzz harness is not built (never a pass); PASS once built |
| `api-security` | `npm test` in `services/api` | FAIL on macOS (darwin sandbox; 190/192 pass), green on Linux CI |
| `wasm-browser` | `sh tests/safety_qualification/gate_wasm.sh` | PASS (in full qualification runs; ~465 s) |
| `ci-policy` | `python3 tests/safety_qualification/check_ci_policy.py` | PASS (53 advisory warnings) |
| `verification-fixtures` | `python3 tests/safety_qualification/check_verification_fixtures.py` | PASS |
| `verification-esbmc` | `sh tests/verification/run_esbmc.sh --require 1` | UNAVAILABLE locally (CI installs 8.9.0) |
| `verification-frama-c` | `sh tests/verification/run_frama_c.sh --require 1` | UNAVAILABLE locally (CI installs pinned package) |
| `release-smoke` | `sh tests/safety_qualification/gate_release_smoke.sh` | PASS in full runs |

Injected-defect verification (`tests/safety_qualification/run_injected_defects.py`)
is a separate CI job: it injects a compiler crash, safety-check bypass,
wrong-code regression, ABI break and security regression and requires the
matching gate to fail (5/5 caught in the recorded local run; not re-run in
this audit).

## 4. Sanitizer and external-verification evidence

Program-level sanitizer sweep at the audit base (`43f05202`, the shared
integration branch before compiler fixes; see the sanitizer-verification
report):

| Suite | Normal build | ASan+UBSan compiler (`-DCPLUS_SANITIZE_FUZZ=ON`) | Sanitizer findings |
| --- | --- | --- | --- |
| `tests/run_tests.sh` | 370 passed / 0 failed | 370 passed / 0 failed | none |
| `tests/compiler/concurrency` | 14/0 | 14/0 | none; TSan negative control DETECTED (`rc=-6`) |
| `tests/compiler/data_race` | 15/0 | 15/0 | none |
| `tests/compiler/ownership_lifetime` | 94/0 | 94/0 | none (expected C+ runtime double-free diagnostic on one case) |
| `tests/compiler/fuzz/sanitizer_fuzz.py` | 8 runtime / 2 thread PASS | ASan/UBSan clean | ASan heap-buffer-overflow negative control DETECTED; MSan UNSUPPORTED on arm64 |
| `tests/compiler/ownership_summary` / `provenance` | 13/0, 14/0 | clean | none |

- Host backend sanitizer support on macOS arm64: ASan, UBSan, TSan supported
  through `/usr/bin/clang` probe (`--print-sanitizers`); **MSan UNSUPPORTED**
  (`unsupported option '-fsanitize=memory' for target
  'arm64-apple-darwin27.2.0'`).
- External verifiers: ESBMC reports `BOUNDED_PASS` at the unwind bound (never
  `PROVEN`); Frama-C Eva reports `PASS` for zero alarms in scope (not an ACSL
  proof); WP and E-ACSL are not delivered ([VERIFICATION.md](../VERIFICATION.md)).
  Both are UNAVAILABLE on this host.

## 5. Mode coverage (DEFAULT / LEGACY / STRICT)

"Default" is the safe default mode (warnings are errors); `--strict` is the
fail-closed mode; `--legacy-c` disables C+ safety analysis for compatibility.

| Suite / fixture group | DEFAULT | STRICT | LEGACY | Evidence |
| --- | --- | --- | --- | --- |
| `tests/compiler/strict_rules/run_strict_rules.py` | included | main mode | — | 20 rules VERIFIED |
| `tests/compiler/strict_rules/run_strict_fail_closed.py` | included | main mode | — | 49/49 matrix entries |
| `tests/core/strict_mode.sh` | yes | yes | — | 22/0 |
| `tests/compiler/concurrency/run_suite.py` | both modes per case | yes | TSan runtime probe with `--legacy-c` | 58/0 |
| `tests/compiler/data_race/run_suite.py` | yes | yes | — | 15/0 |
| `tests/compiler/nonnull/run.sh` | rejects | rejects | must emit no tag | PASS |
| `tests/compiler/scanf_format/run_suite.py` | both modes | yes | — | 23/23 |
| `tests/compiler/ownership_contracts/run_suite.py` | accepted control + non-strict cases | rejects `_Atomic` pointer externs | disclosed and accepted | 8/0 |
| `tests/compiler/provenance/run_suite.py` | yes | yes | `addr_of_release_fnptr_legacy_disabled` control | 25/0 |
| `tests/compiler/ownership_lifetime/run_suite.py` | yes | yes | yes (per #407 table) | 94/0 |
| `tests/compiler/driver_issue_833/run_suite.py` | yes | yes | yes | 53/0 |
| `tests/abi/codegen_cross_tu/run.sh` (merged #856) | yes | yes | yes | 4 cases × 3 modes = 12/12 on `develop` |
| `tests/compiler/abi_real_world/run_suite.py` | yes | yes | yes | clang oracle agrees in all modes, 36/0 |
| `tests/spec_conformance/` | yes | yes | C-only cases | 118/0/2 unsupported |
| `tests/runtime/run_runtime_tests.sh` | yes | yes | plain longjmp outside try unchanged | 13/13 |
| `tests/examples/run_all.sh` | yes (default safe) | — | explicit compatibility shims only | `EXAMPLES_ALL 7 7 0 0` |

`--legacy-c` emits no C+ safety diagnostics or checks by design (documented in
[LIMITATIONS.md](../LIMITATIONS.md)); it is tested for behavior
preservation, not safety. Browser WASM `--strict` fails closed (UNSUPPORTED)
because the frontend has no Clang AST analysis.

## 6. Reproduction notes

- Fresh worktree runs need the auxiliary archives for the examples/ABI/WASM
  suites: `sh tests/libc/build_libc.sh`, `sh scripts/build_safecrt.sh`, and
  (for `fuzz-smoke`) the `build-fuzz-asan` harness.
- `tests/abi/run_abi_layouts.sh` and `tests/abi/run_abi_compat.sh` hardcode
  `./build/c+`; `tests/visibility` expects `build/libcplus_runtime.a`. Build
  the compiler in `build/` (or provide equivalent artifacts) before reading
  those suites as green.
- Suites may rewrite tracked result fixtures under `tests/` and
  `docs/compiler/strict_rules_matrix.json`; restore them before committing.
- Time-bounded serverless/website tests flake on a saturated host; re-measure
  before classifying red as a regression.
