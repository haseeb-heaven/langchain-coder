# CPLU-126 safety fix regression checks

Run:

```sh
CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/robustness_fixes/run_fixes.py
```

Covers the fixes in `compiler/Analysis/ConcurrencyAnalysis.cpp` and
`compiler/Analysis/OwnershipAnalysis.cpp`:

- thread entry discovery through explicit casts, `&w`, and same-TU wrapper
  function-pointer parameters; unresolved entry fails closed in STRICT
- host (`main`) access events so main-writes vs worker-reads are compared
- STRICT fails closed when a thread entry calls a function with no body in
  the translation unit (cross-TU helper writes cannot be summarised yet)
- cross-TU callback release summary propagates `free` through a function
  pointer parameter, rejecting the stale read; same-TU and direct cross-TU
  release remain positive controls
- ignored `pthread_create` results are accepted (fixed false positive) while
  failure-branch reads stay rejected by the existing compile_fail fixture
