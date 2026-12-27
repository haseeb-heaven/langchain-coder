# Concurrency issue reproducers (#814 + localtime allowlist)

Fixtures for the address-of alias-tracking gap in #814 and for treating
`localtime`/`gmtime` as thread-safe externals.

Every fixture is compiled twice with the repository `c+`:

- DEFAULT: `c+ -fsyntax-only --sanitize=none <case>`
- STRICT: `c+ -fsyntax-only --strict --sanitize=none <case>`

Run the suite with a compiler built from the same tree:

```
CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/concurrency_issue_tests/run_cases.py
```

Pass one or more case names after the script to run a subset. The runner writes
`results/summary.json` and `results/summary.txt`.

## Expected outcomes

Race cases (`kind: race`) must be rejected in STRICT with `[CPLUS-RACE]
DETECTED` naming the expected base location and thread entry, and must produce
the same warning (non-fatal) in DEFAULT.

External cases (`localtime_two_threads`, `gmtime_two_threads`) must be rejected
in STRICT with a `[CPLUS-RACE]` diagnostic naming the external call, because
both functions return a shared static `struct tm` and are not known
thread-safe. DEFAULT must emit the `[CPLUS-RACE] DETECTED` warning for the
stateful external; the warning may be fatal in DEFAULT mode, so the runner
does not require a zero exit code.

Safe controls (`kind: safe`) must be accepted in both modes with no DETECTED
race: local objects reached through address-of, stale-alias clearing on
pointer reassignment, mutex-protected aliases, a known-safe external
(`strlen`), and nested scopes that shadow pointer names with local objects.

## Fixtures

| Case | Covers |
| --- | --- |
| `addr_of_global` | `p = &global; *p = value;` |
| `addr_of_global_copied_pointer` | `q = p; *q = value;` |
| `addr_of_global_struct_member` | address of a global struct member |
| `addr_of_global_struct_then_member` | address of global struct, then `p->member = value` |
| `addr_of_global_array_element` | address of a global array element |
| `casted_parenthesised_addr_of` | casted and parenthesised address-of |
| `direct_deref_of_addr_of` | `*(&global) = value;` |
| `pointer_reassignment_to_global` | local pointer reassigned from local to global |
| `nested_scope_shadowed_pointer` | outer alias must survive an inner shadowing declaration |
| `nested_scope_shadowed_globals` | two shadowed aliases to different globals |
| `two_threads_direct_and_addr_of` | direct write in `w1` conflicts with `&global` write in `w2` |
| `localtime_two_threads` | `localtime()` called by two thread entries, returned storage written |
| `gmtime_two_threads` | `gmtime()` called by two thread entries, returned storage written |
| `safe_local_address_alias` | local scalar/struct/array through address-of must not be shared |
| `safe_pointer_reassignment_clears_alias` | reassigning a pointer away from a global clears the alias |
| `safe_locked_alias` | alias write inside a mutex is accepted |
| `safe_extern_control` | known-safe external (`strlen`) remains accepted |
| `safe_nested_scope_shadow_control` | nested shadowing of local aliases stays clean |
