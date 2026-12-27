# C+ browser compiler status

Date: 2026-12-22

Status: **implemented and verified in Node; the browser playground now uses the real pipeline.**

The C+ compiler does not link as a native WebAssembly LLVM/Clang build. Instead, the playground uses:

- the real LLVM-free C+ lowering frontend (rewriter, static bounds, non-null, RAII, exception frames, dynamic bounds instrumentation),
- real Clang wasm to compile the lowered C to WebAssembly,
- real wasm-ld to link the Clang output with the C+ runtime, libc, math, and `libsetjmp`,
- the browser WASI shim to execute the linked `.wasm`.

## Known limitation

The browser pipeline does not run the native Clang AST safety checks or the ownership analysis in process. The native C+ safety checks that live in `compiler/Sema/*` are not part of this browser path. The compiler is honest about that limitation; it does not claim full Safe-mode parity.

The LLVM-free frontend does run token-level lifetime, escape and same-call borrow checks (`compiler/Sema/SourceLifetimeCheck.cpp`, `compiler/Sema/SourceEscapeCheck.cpp`, `compiler/Sema/SourceBorrowCheck.cpp`): same-function use-after-release, double release, one-step pointer alias reuse, frame-local addresses escaping through an out-parameter (including local array elements with constant or non-constant indices), returning the address of a local, and same-call write/write aliasing are rejected with `[CPLUS-LIFETIME]` / `[CPLUS-PROVENANCE]` / `[CPLUS-BORROW]`. Thread creation fails closed with `[CPLUS-WASM]` because the WASI target is single-threaded; read/write aliasing (`fill(p,p)`), interprocedural/cross-TU checks and STRICT remain native-only (a strict-mode request fails closed with `[CPLUS-WASM]`).

The native compiler itself is unchanged.

## Verified behavior

- All four playground examples compile and run.
- C+ lowering errors are reported with source locations.
- Clang reports syntax/type errors for lowered C.
- Program stdout, stderr, and exit code are returned.
- The same compiler instance can run repeatedly.
- Node tests: `node website/tests/compiler-wasm.test.mjs`.
