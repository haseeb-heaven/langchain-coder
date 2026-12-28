# Strict-safe subset conformance suite (spec v0.1)

Permanent, self-contained suite for
`docs/compiler/strict_safe_subset.md`. It owns only files in this directory
plus the generated matrix `docs/compiler/strict_rules_matrix.json`.

## Layout

- `rules.json` — source of truth: rule IDs, mechanisms, fixture expectations.
- `fixtures/pos_*.c` / `neg_*.c` — one positive and one negative fixture per rule.
- `run_strict_rules.py` — runner; hard timeouts, exact exit-status and diagnostic
  substring assertions, no skips, no `|| true`.
- `results/summary.json`, `results/summary.txt` — full execution evidence.

## Run

```sh
CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/strict_rules/run_strict_rules.py
```

Exit code is 0 only when every fixture met its assertion. Timeout
(`CPLUS_STRICT_TIMEOUT`, default 45 s) is always a FAIL. `check` rules use
`check --strict --sanitize=none`; `BOUNDS-DYNAMIC-RUNTIME` builds and executes
the binary to exercise the runtime guard.

The runner generates `docs/compiler/strict_rules_matrix.json`: `status` is
`VERIFIED` only for rules whose two fixtures were actually executed and
passed. `false_positives` and `false_negatives` are recorded separately with
concrete fixture names, reasons and observed exit codes.

## Adversarial addition (per-rule mutations / near-misses)

The base suite above is unchanged. A compact, table-driven addition covers a
representative nine-rule subset. The original five rules are
`ARITH-OVERFLOW`, `BOUNDS-FIXED`, `LIFETIME-UAF`,
`LIFETIME-DOUBLE-FREE` / `OWNER-DOUBLE-FREE` and `THREAD-RACE`. Issue #252
safe-concurrency adds four rules: `RACE-PREVENTION` (data-race prevention),
`THREAD-OWNERSHIP` (thread-safe ownership), `ATOMIC-OPS` (atomic operations)
and `WORKER-DATASTACK` (worker-local data stacks). The real thread-local
`goose_stack` build-and-run regression lives in
`tests/compiler/issue252_datastack/`; these cases are compile-time checks of
worker-local confinement using existing `cplus_alloc`/`cplus_release` and
pthread APIs.

- `adversarial.json` — one MUTATION (a cast/alias/equivalent-form bypass that
  must be rejected with an exact diagnostic substring) and one NEAR-MISS (a
  legal boundary form that must be accepted) per rule.
- `fixtures/mut_*.c`, `fixtures/near_*.c` — the eighteen extra fixtures.
- `run_adversarial.py` — reuses the base runner's execution/assertion
  conventions; writes only `results/summary_adversarial.json` and
  `results/summary_adversarial.txt`.

```sh
CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/strict_rules/run_adversarial.py
```

Measured with the existing `build/c+`: 9 rules covered, 18/18 cases PASS
(9 mutations rc=1, 9 near-misses rc=0), 0 FAIL, 0 timeouts, 0 false positives,
0 false negatives. The exact commands, exit codes and counts are recorded in
`results/summary_adversarial.txt` / `.json`.


## STRICT fail-closed diagnostic matrix

`run_strict_fail_closed.py` pins every safety diagnostic tag found in the
compiler under `--strict --no-werror`: each `error` entry must exit 1 with an
`error:` diagnostic (proving it is not merely a warning promoted by the
default warning policy), and each `advisory` entry must stay a note at exit 0.
It also fails if a diagnostic tag appears in compiler sources without a matrix
classification.

```sh
CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/strict_rules/run_strict_fail_closed.py
```

`fail_closed_matrix.json` is the catalogue. Entries may include a
`positive_fixture` that must stay accepted under the same STRICT command, and
RaiiLowering warning-only paths are now pinned as errors or documented as
advisory entries.

