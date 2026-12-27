# STRICT concurrency probes (#809)

Standalone probes for the "not established" cases named in issue #809:

- unknown external functions called from a thread entry (and the host path);
- unresolved thread-entry expressions passed to `pthread_create`;
- indirect calls through function pointers inside a thread entry;
- cross-TU callees with no summary.

Each probe is compiled twice with `-fsyntax-only --sanitize=none`: once in
DEFAULT mode and once with `--strict`. The runner records the exit code and
diagnostics, classifies the observed verdict, and compares it with the expected
outcome derived from #809:

- STRICT must not accept unknown behaviour as race-free;
- a missing summary or unresolved target is NOT ESTABLISHED, not DETECTED;
- a genuine conflicting unsynchronised access is DETECTED;
- known externals and verified same-TU lock helpers remain accepted.

Run from the repository root:

```sh
CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/strict_concurrency_probes/run_probes.py
```

The runner exits non-zero when any probe does not meet its expected outcome and
writes `results/summary.json` and `results/summary.txt`. The baseline below
was recorded on `631cb41c` (the current `fix/compiler-concurrency-correctness`
head when the probes were created); a green run is expected only after the
fail-closed gaps listed at the bottom are fixed.

## Baseline results (commit 631cb41c)

| Probe | Program summary | DEFAULT | STRICT | Correct per #809? |
| --- | --- | --- | --- | --- |
| `positive_direct_race` | Thread writes an unsynchronised shared global directly. | DETECTED (rc 1) | DETECTED (rc 1) | YES — detects the real race. |
| `positive_safe_lock` | Thread protects the shared write with a mutex. | ACCEPT (rc 0) | ACCEPT (rc 0) | YES — safe control accepted. |
| `positive_same_tu_helper_lock` | Same-TU helper takes the mutex around the shared write. | ACCEPT (rc 0) | ACCEPT (rc 0) | YES — same-TU lock summary accepted. |
| `unknown_external_thread` | Thread calls an extern with no body/contract. | ACCEPT (rc 0; generic NOT ESTABLISHED note) | REJECT NOT ESTABLISHED (rc 1; no body, cannot establish) | YES — fails closed, not reported as DETECTED. |
| `unknown_external_thread_race` | Thread calls an unknown extern and also races a global. | DETECTED (rc 1) | DETECTED (rc 1; plus unknown-call error) | YES — the real race is still detected. |
| `unknown_external_nested_helper` | Thread calls a same-TU helper that calls an unknown extern. | ACCEPT (rc 0; generic NOT ESTABLISHED note) | REJECT NOT ESTABLISHED (rc 1) | YES — recursive walk flags the unknown callee. |
| `known_external_thread` | Thread calls allowlisted `printf`. | ACCEPT (rc 0) | ACCEPT (rc 0) | YES — allowlist avoids a false failure. |
| `host_unknown_external` | Host `main` calls an unknown extern while a thread is running. | ACCEPT (rc 0; generic note) | ACCEPT (rc 0; generic NOT ESTABLISHED + MULTITU note only) | **NO** — unknown external on the host path is not fail-closed in STRICT. |
| `thread_entry_no_body` | Entry function declared but not defined in this TU. | ACCEPT (rc 0; specific NOT ESTABLISHED note) | REJECT NOT ESTABLISHED (rc 1; via CPLUS-FFI pointer-effect gate) | YES outcome; caveat: concurrency analysis itself only emits a note. |
| `cross_tu_entry_no_body` | Entry defined only in a sibling TU that writes a shared global. | ACCEPT (rc 0; specific note) | REJECT NOT ESTABLISHED (rc 1; via CPLUS-FFI gate) | YES outcome; same caveat. |
| `unresolved_entry_call` | `pthread_create` entry is a call returning a function pointer. | ACCEPT (rc 0; specific note) | REJECT NOT ESTABLISHED (rc 1; cannot resolve thread entry) | YES — fails closed. |
| `unresolved_entry_global_fnptr` | Entry is a global function pointer assigned in `main`. | ACCEPT (rc 0; specific note) | REJECT NOT ESTABLISHED (rc 1; cannot resolve thread entry) | YES — fails closed. |
| `unresolved_entry_conditional` | Entry is `pick ? worker_a : worker_b`. | ACCEPT (rc 0; specific note) | REJECT NOT ESTABLISHED (rc 1; cannot resolve thread entry) | YES — fails closed. |
| `entry_param_resolved_race` | Wrapper parameter resolves to a concrete racy entry. | DETECTED (rc 1) | DETECTED (rc 1) | YES — resolution still finds the race. |
| `indirect_call_global_fnptr_race` | Thread calls a global function pointer to a helper that races a global. | ACCEPT (rc 0; generic note) | ACCEPT (rc 0; generic NOT ESTABLISHED note only) | **NO** — hidden race/unknown call accepted in STRICT. |
| `indirect_call_local_fnptr_race` | Thread calls a local function pointer initialised to a racy helper. | ACCEPT (rc 0; generic note) | ACCEPT (rc 0; generic NOT ESTABLISHED note only) | **NO** — hidden race accepted in STRICT. |
| `cross_tu_callee` | Thread calls a sibling-TU function that writes a sibling global. | ACCEPT (rc 0; generic note) | REJECT NOT ESTABLISHED (rc 1; no body, cannot establish) | YES — fail-closed; not misreported as a detected race. |
| `cross_tu_lock_helper` | Thread calls a sibling-TU helper that locks a mutex and updates a global. | ACCEPT (rc 0; generic note) | REJECT NOT ESTABLISHED (rc 1; no body, cannot establish) | YES — no cross-TU summary exists, so STRICT fails closed. |

## Confirmed gaps (baseline 631cb41c)

1. **Indirect calls are skipped entirely by the strict external-call check.**
   `walkCall` uses `call->getDirectCallee()`; when the callee is a function
   pointer the name is empty and the strict "no body / cannot establish" gate is
   skipped. Both indirect-call probes compile cleanly in STRICT even though the
   call reaches an unsynchronised global write.
2. **Unknown host-side calls are not fail-closed in STRICT.** The strict
   external-call gate is guarded by `!hostMode_`, so `main` calling an unknown
   extern while a thread runs is accepted with only a generic MULTITU note.
3. **Unresolved thread entries fail closed, but in a few shapes the rejection
   comes from the CPLUS-FFI pointer-effect gate, not from the concurrency
   analysis.** The concurrency pass emits only a NOT ESTABLISHED note for a named
   entry with no body. The observable STRICT result is still a rejection, so the
   probe records the outcome as correct, but the diagnostic source is recorded
   for the fix owner.

Everything listed above is in the probe table; no compiler source was changed by
this directory.
