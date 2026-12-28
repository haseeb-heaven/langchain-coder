# Safety audit reproducers (CPLU-114)

One minimal positive (safe) and negative (unsafe) reproducer per documented
safety gap on develop HEAD `28d26109`. Expectation levels are pinned to that
HEAD (browser expectations updated for the token-level checks), so a mismatch means a documented guarantee moved and the limitation docs
must follow.

Run from the repository root:

```sh
CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/safety_audit_reproducers/run_audit.py
```

| Area | Positive | Negative | Observed on HEAD | Classification |
| --- | --- | --- | --- | --- |
| Pointer provenance / temporal safety | `provenance_ok.cp` | `temporal_uaf_neg.cp` | Positive runs (`7`), negative rejected (`CPLUS-LIFETIME use-after-free`) | FIXED (same TU) |
| Dynamic-index pointer escape | `escape_dynamic_ok.cp` | `escape_dynamic_neg.cp` | Negative rejected in DEFAULT and STRICT (`CPLUS-LIFETIME` escape) | FIXED |
| Read/write aliasing / borrow exclusivity | `alias_disjoint_ok.cp` | `alias_same_call_neg.cp`, `alias_readwrite_neg.cp` | Same-call write/write and read/write alias (`fill(p,p)`) rejected in STRICT | FIXED (single-call) |
| Conditional memory leaks | `leak_ok.cp`, `leak_global_transfer_ok.cp`, `leak_array_transfer_ok.cp` | `leak_early_neg.cp`, `leak_switch_neg.cp`, `leak_goto_neg.cp` | Conditional leaks rejected in STRICT (`possible memory leak`); advisory note in DEFAULT; global/array ownership transfer stays clean | FIXED (STRICT) |
| Cross-TU stale pointers / FFI contracts | `xtu_ok_main.cp` + `xtu_ok_helper.cp` | `xtu_stale_neg_main.cp` + `xtu_ok_helper.cp`, `ffi_unresolved_neg.cp` | Cross-TU UAF rejected; unresolved external accepted in DEFAULT and rejected in STRICT | FIXED (cross-TU free) / PARTIAL (FFI) |
| General data-race detection | `race_ok.cp`, `race_byvalue_ok.cp` | `race_neg.cp` | Direct and one-level helper-mediated unsynchronized writes to shared globals rejected; by-value struct helper stays clean | PARTIAL |
| Exception cleanup semantics | `exception_ok.cp` | `exception_neg.cp` | Throw over a live owner rejected; explicit drop before throw runs and prints `D1 caught`; generated exception helpers no longer trip STRICT | FIXED |
| Browser WASM safety parity | `wasm_parity.mjs` bounds cases, caller-owned pointer through out-param and read/write alias | `wasm_uaf_neg.cp`, `escape_dynamic_neg.cp`, `alias_same_call_neg.cp` | Bounds checks reject/trap; same-function UAF, out-parameter and local-array-element escape are rejected with `[CPLUS-LIFETIME]`; same-call write/write aliasing rejected with `[CPLUS-BORROW]`; local-address returns rejected with `[CPLUS-PROVENANCE]`; thread creation fails closed with `[CPLUS-WASM]`; interprocedural/cross-TU checks and STRICT remain native-only | PARTIAL |

Nobody claims complete memory safety. See `docs/LIMITATIONS.md` §7 and
`docs/spec/models/` for the documented guarantee levels.
