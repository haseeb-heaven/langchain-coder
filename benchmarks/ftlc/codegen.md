# Codegen notes (Apple M2 arm64, 2026-12-26)

Inspected from `-S` listings for GCC, Clang and C+ (`c+ ... -S`), and from
`llvm-objdump -d` for FTLC (`ftlc -S` reports "no listing for target a64-macos yet").
The same findings are summarised in the README four-compiler section.

## bench8b.c — scalar loop, loop-carried dependency

* GCC 14.2.0 `-O2`: 7-instruction scalar loop, `madd` for the LCG step, `add`,
  `eor` chain, one compare/branch. Not vectorised (dependency chain).
* Clang 21.0.0 `-O2`: same 7-instruction scalar loop (identical instruction mix).
* C+ 0.4.0-alpha `--release --legacy-c`: assembly identical to Clang `-O2`.
* C+ 0.4.0-alpha `--release` (safe): hot loop identical to Clang `-O2`; no
  sanitizer checks remain inside the loop.
* FTLC 0.4.23 default (`-O3`): scalar loop unrolled 2x, two `madd` blocks per
  branch, then a scalar tail; no vectorisation.

## bounds_sum.c — masked dynamic index

* GCC `-O2`: one `ubfiz` + `ldrsw` per iteration, scalar.
* Clang `-O2`: `and` + `ldr` + `add` per iteration, scalar; stack canary added.
* C+ `--release --legacy-c`: identical to Clang `-O2`.
* C+ `--release` (safe): lowered to C and compiled by Clang **with** the explicit
  safety checks kept in the loop: `adds x2, x9, w11, uxtw #2; b.hs` (bounds) and
  `adds x11, x1, x2; b.vs` (signed overflow). This is the measured guard cost.
* FTLC default: loop unrolled 2x, two `and`/`ldrsw`/`add` chains per branch, no
  bounds check, no stack canary. FTLC links a static runtime; every binary here
  is 49,856 bytes.
