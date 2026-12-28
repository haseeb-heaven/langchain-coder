# Issue #833 driver regressions: stale outputs on failed builds

`run_suite.py` covers the failure-path output contract of the C+ driver: any
failed build/compile/assembly/preprocess invocation must not leave a previous
output at the target path.

## Cases

- DEFAULT, LEGACY and STRICT: a successful build creates `-o out`, then a
  frontend rejection, a backend compile error, and a `run`-command build
  failure each exit non-zero **and** remove `out`.
- Default output names: a failed build removes a previously built `a.out`.
- STRICT pass-through gate rejection removes a previously built `out`.
- A failed sanitizer capability probe (`--sanitize=memory` on hosts that reject
  it) removes a previously built `out`; on hosts that support it the build
  succeeds and keeps the output.
- `-c` explicit `-o out.o` and derived `<stem>.o`, and `-S` derived `<stem>.s`,
  are removed when that build fails; a multi-TU `-c` failure removes outputs of
  earlier translation units from the same invocation.
- `check` never deletes a file named by `-o`, and an `-o` path equal to an
  input source never deletes the source.

## Run

```sh
CPLUS_BIN=$PWD/build/c+ python3 tests/compiler/driver_issue_833/run_suite.py
```

Before the fix (develop 90065a69), the stale-output assertions fail; after
the fix all 53 assertions pass.
