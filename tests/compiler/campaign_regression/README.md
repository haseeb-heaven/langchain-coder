# Deep-validation campaign regression suite

Minimal reproducers collected from the P0/P1/P2 deep-validation agents so
they run on every CTest/CI pass.

Run:

```sh
CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/campaign_regression/run_suite.py
```

Cases:

- **P0 VLA lifetime escape** — `vla_return_element.c` (bugcat4),
  `vla_return_array.c` (bugcat6), `vla_return_alias.c`,
  `vla_return_conditional.c`, `vla_global_escape.c`.  Each must be rejected
  with exit 1 and a `[CPLUS-...]` diagnostic in default and strict modes.
- **P0 pointer provenance** — `cast_oob.c` must be rejected by strict
  `[CPLUS-BOUNDS]`; `ptr_arith_oob.c` must build and trap with the runtime
  out-of-bounds access diagnostic (`exit 101`).
- **P1 VLA semantics** — `vla_sizeof_ident.c`, `vla_multi_declarator.c`,
  `vla_runtime_lengths.c` (lengths 1, 3, 5, 7) and `vla_type_sizeof.c` run
  under strict mode with exact stdout.
- **P2 analyzer quality** — `managed_loop_alloc.c` pins the flow-analyzer
  declaration fix; `comma_operator.c` pins a valid comma operator in a
  for-loop increment.
- **P1 stream cache** — when `tests/crt/unit/test_stream_reuse_tmpfile.c`
  is present it is built and executed here as well as by the CRT unit suite.

Every rejection asserts exit 1 plus a C+ diagnostic.  A crash, signal,
timeout or missing compiler is reported as an infrastructure failure, never
as a passing rejection.
