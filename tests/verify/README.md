# Unified verification matrix (CPLU-260, Agent 10)

One entry point over the verification dimensions the project tests:
positive and negative compilation, runtime correctness, boundary conditions,
invalid operations, allocation failures, repeated construction/destruction,
nested containers, generic user-defined types, move/copy, cross-TU behaviour,
C interoperability, ABI compatibility, multithreading, sanitizers, fuzzing,
regressions and performance.

The matrix reuses the existing deep suites instead of duplicating them, and
adds small dimension fixtures under `cases/<dimension>/` where no direct
fixture existed. A PASS covers only the probe's declared scope; it is not a
proof of whole-program safety.

## Run

```sh
# every dimension (needs a built compiler)
CPLUS_BIN=$PWD/build/c+ python3 tests/verify/run_verification.py

# list dimensions and probes without running anything
python3 tests/verify/run_verification.py --list

# a subset while iterating
python3 tests/verify/run_verification.py --only boundary_conditions,move_copy

# skip probes marked slow (full suite, concurrency, fuzz smoke)
python3 tests/verify/run_verification.py --fast
```

Reports are written to `build/verification/verification-report.json` and
`build/verification/verification-report.md`, with per-probe logs under
`build/verification/logs/<dimension>/`.

## Fail-closed statuses

| Status | Meaning |
| --- | --- |
| `PASS` | the probe ran and met its exact expectation |
| `FAIL` | wrong exit code, stdout mismatch, missing diagnostic, timeout |
| `UNSUPPORTED` | command probe exited 4 (target/tool combination unsupported) |
| `UNAVAILABLE` | command probe exited 3 (required tool unavailable) |
| `NOT_TESTED` | a dimension produced no execution evidence |
| `INFRA_ERROR` | the probe could not be launched, or the compiler crashed |

Only `PASS` is a pass; the runner exits non-zero unless every selected
dimension is `PASS`. A missing compiler binary, a crash signal and an
unexpected exit code are never converted into a rejection or a pass.

## Probes

`dimensions.json` declares each dimension with two kinds of probes:

- `command` runs an existing suite from the repository root with
  `{cplus}` / `{root}` placeholders in its arguments and environment.
- `fixtures` runs the files in `cases/<dir>/`:
  - `<name>.pass.c` / `.cp` — compile with `c+ --no-werror` and run; exit 0
    and exact stdout match against `<name>.expected`.
  - `<name>.fail.c` / `.cp` — `c+ -fsyntax-only` must exit 1 and the
    diagnostic must contain the `<name>.fail.err` substring.
  - `<name>.trap.c` / `.cp` — compile and run; the exit code must equal
    `<name>.trap.exit` (default 134) and stderr must contain the
    `<name>.trap.stderr` substring.
  - `<name>.extra` lists additional source files for the same compilation
    (cross-TU and C interoperability fixtures).

## New stdlib API verification

`stdlib_api_registry.json` tracks the stdlib modernization workstreams that
add public APIs (workstream id, PR, headers, tests, key API terms, test
commands). `run_stdlib_api_verification.py` reports one consolidated status
per workstream:

```sh
CPLUS_BIN=$PWD/build/c+ python3 tests/verify/run_stdlib_api_verification.py
```

A workstream whose new API terms are not yet on this head is `NOT_TESTED`
("pending PR #NNN"), never `PASS`. Once landed it is `PASS` only when its
header and tests exist, every API term is referenced by those tests, and every
listed test command exits 0; otherwise it is `FAIL`.

## Existing infrastructure reused per dimension

| Dimension | Fixtures | Reused suite |
| --- | --- | --- |
| positive_compilation | `cases/positive_compilation` | `tests/spec_conformance/run_spec_conformance.sh` |
| negative_compilation | `cases/negative_compilation` | `tests/compiler/strict_rules/run_strict_fail_closed.py`, `run_strict_rules.py` |
| runtime_correctness | `cases/runtime_correctness` | `tests/core/run.sh` |
| boundary_conditions | `cases/boundary_conditions` | `tests/compiler/bounds_arithmetic/run_suite.py` |
| invalid_operations | `cases/invalid_operations` | `tests/compiler/safety_matrix/run_safety_matrix.py` |
| allocation_failures | `cases/allocation_failures` | `tests/libc/run_alloc_fault_matrix.sh` |
| repeated_construction_destruction | `cases/repeated_construction_destruction` | `tests/compiler/raii_cleanup/run_suite.py` |
| nested_containers | `cases/nested_containers` | `tests/cplus_stl/run_templates.sh` |
| generic_user_defined_types | `cases/generic_user_defined_types` | `tests/compiler/generic_functions/run_generic_functions.sh` |
| move_copy | `cases/move_copy` | `tests/compiler/raii_transfer/run_suite.py` |
| cross_tu_behaviour | `cases/cross_tu_behaviour` | `tests/compiler/ownership_summary/run_suite.py` |
| c_interoperability | `cases/c_interoperability` | `tests/compiler/abi_gate/run.sh` |
| abi_compatibility | — | `tests/abi/run_abi_layouts.sh`, `tests/abi/run_abi_compat.sh` |
| multithreading | `cases/multithreading` | `tests/compiler/concurrency/run_suite.py` |
| sanitizers | — | `tests/safety_qualification/gate_sanitizers.sh` |
| fuzzing | — | `tests/compiler/fuzz/check_corpus.sh`, `tests/safety_qualification/gate_fuzz.sh` |
| regressions | — | `tests/compiler/campaign_regression/run_suite.py`, `tests/run_tests.sh` |
| performance | — | `tests/verify/run_performance_smoke.py` |
