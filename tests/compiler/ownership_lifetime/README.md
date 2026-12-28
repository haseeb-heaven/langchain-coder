# Ownership and lifetime residual audit (#407, parent #289)

Minimal positive and negative reproducers for the four documented residual gaps
on develop. `run_suite.py` runs each case in DEFAULT, STRICT and (where it
matters) LEGACY mode and asserts the guarantee level observed:

```sh
CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/ownership_lifetime/run_suite.py
```

`results/summary.json` records every case, its classification and the exact
exit code/diagnostic. `cases/` holds the reproducer sources.

| Gap | Case | Classification | Observed |
| --- | --- | --- | --- |
| Stale cross-TU handle after allocator address reuse | `reuse_main.cp` + `reuse_holder.cp` | UNSUPPORTED-BY-DESIGN (DEFAULT), FAIL-CLOSED (STRICT) | DEFAULT `check` exits 0 with only provenance notes (the stale release frees the live block); `--strict` `check` and `build` exit 1 on `[CPLUS-FFI]` and `release of pointer 'stale'` |
| Borrow / exclusivity | `excl_addr.cp`, `excl_ptr.cp`, `excl_distinct.cp` | FIXED | write/write single-call alias rejected in DEFAULT and STRICT; distinct objects accepted |
| Out-parameter escape variants (round 2) | `escape_out_alias.cp`, `escape_out_cast.cp`, `escape_out_cond.cp`, `escape_out_array_decay.cp`, `escape_out_field_addr.cp`, `escape_out_local_copy.cp`, `escape_out_struct_copy.cp` | FIXED | `address of local escapes through out-parameter` / `struct holding the address of a local escapes` in DEFAULT and STRICT |
| Out-parameter escape through a local array element | `escape_out_indirect_array.cp`, `escape_out_dynamic_array.cp` | FIXED for constant index (#441), UNSUPPORTED for dynamic index | constant-index slot (`slot[0]`) holding `&local` is rejected in DEFAULT and STRICT; dynamic-index read (`slot[i]`) is accepted in both modes and pinned as UNSUPPORTED |
| Out-parameter escape through local copies, integer round-trip, or local struct/union field read (round 3) | `escape_out_two_step.cp`, `escape_out_int_roundtrip.cp`, `escape_out_field_read.cp`, `escape_out_union_field.cp` | FIXED | rejected (`address of local escapes through out-parameter`) in DEFAULT and STRICT |
| Conditional ownership leak on an early return, loop exit, `break`, `continue` or conditional release | `leak_possible_early.cp`, `leak_possible_loop.cp`, `leak_possible_break.cp`, `leak_possible_continue.cp`, `leak_conditional_release.cp` | FIXED in STRICT (advisory note in DEFAULT) | `possible memory leak` note in DEFAULT, error in STRICT; safe `if (!p) return` guard (`leak_null_guard_ok.cp`) and release-before-break loop (`leak_loop_release_ok.cp`) stay clean |
| Conditional leak through `goto` / `switch` | `leak_goto_skip.cp`, `leak_switch_skip.cp` | FIXED in STRICT | the walker follows goto/label edges and switch arms; STRICT rejects `possible memory leak` (goto also emits the cleanup-bypass warning) |
| Pointer escape through varargs / callback to an unresolved external | `unresolved_varargs.cp`, `unresolved_callback.cp` | PARTIAL | DEFAULT accepts; `check --strict` fails closed with `[CPLUS-FFI]` |
| Cross-TU function that stores a caller pointer | `xtu_store_main.cp` + `xtu_store_impl.c` | PARTIAL | DEFAULT accepts; `check --strict` fails closed with `[CPLUS-FFI]` |
| Pre-`realloc` pointer use/release | `realloc_stale.cp`, `realloc_old_release.cp`, `realloc_read_stale.cp` | FIXED | read-only and write use/release rejected (`superseded by realloc`); checked NULL-branch cases `realloc_checked_ok.cp`, `realloc_null_branch_ok.cp` and failure-branch read `realloc_fail_branch_read_ok.cp` accepted |
| Unknown-provenance release through a function pointer / same-TU helper | `unknown_release_fnptr.cp`, `unknown_release_helper.cp` | FAIL-CLOSED in STRICT | DEFAULT note/accept; `--strict` rejects; `helper_release_ok.cp` (tracked allocation) accepted |
| Loop-carried double release | `loop_double_free.cp` (runtime guard) | RUNTIME-CHECKED | static `check` accepts one iteration; runtime exits 104 `double free` |
| Borrow / exclusivity, read-write overlap | `excl_readwrite.cp` (`fill(p, p)`) | UNSUPPORTED-BY-DESIGN | accepted in DEFAULT and STRICT; see `docs/spec/models/borrow-exclusivity.md` |
| Typed lifetimes | `escape_out_field.cp`, `escape_out_index.cp`, `escape_global.cp` | FIXED | `out->f = &local`, `arr[i].f = &local` and global stores rejected in both modes; `escape_out_ok.cp` (parameter pointer) accepted and runs |
| General temporal safety / UAF | `uaf_same_tu.cp`, `uaf_int_roundtrip.cp`, `uaf_union.cp`, `xtu_free_main.cp` + `xtu_free_helper.cp` | FIXED | alias, integer round-trip, union and cross-TU sibling free rejected (`use-after-free`); `xtu_safe_main.cp` accepted and runs |
| Unresolved external calls with pointer effects | `unresolved_ext.cp` | PARTIAL | DEFAULT accepts (no diagnostic); `check --strict` fails closed with `[CPLUS-FFI]`; `--strict` build discloses with `[CPLUS-MULTITU]` |
| `cplus_release` of a pointer with unknown provenance | `unknown_release.cp` | FAIL-CLOSED in STRICT | DEFAULT note only; `--strict` rejects with `[CPLUS-PROVENANCE]`; plain C `free` keeps the advisory note |
| Cross-TU resource effects | `resource_main.cp` + `resource_impl.cp` + `ops.hp` | FIXED (destructor runs once), FAIL-CLOSED in STRICT check | build+run prints `eat 5 / after eat / drop 5`; `check --strict` rejects the unresolved callee |

`--legacy-c` disables these diagnostics; the suite pins that (`reuse_legacy_disabled`,
`escape_out_field_legacy`).

## Why the reuse shape cannot be rejected in DEFAULT

A raw pointer is one machine word and carries no generation token. At the
release site the legitimate handle and the stale handle are bit-identical and
both name a live block, so neither a compile-time alias check nor a runtime
address ledger can separate them without a changed pointer representation or
runtime metadata (`docs/LIMITATIONS.md` §7, `docs/NULLABILITY_AND_OWNERSHIP.md`
§2). STRICT therefore fails closed instead of claiming a proof; it is not a
complete borrow checker, typed lifetime system or general memory-safety proof.
