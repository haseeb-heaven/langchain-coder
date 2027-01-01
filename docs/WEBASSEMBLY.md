# C+ in the browser (WebAssembly)

The [playground](https://haseeb-heaven.github.io/c-plus/playground/) compiles
and runs the editor's source in the browser with the real C+ toolchain — there
is no server round trip and no canned output. Diagnostics, program stdout,
program stderr and the program exit code all come from a genuine compile.

This document describes how that pipeline is assembled, which files ship, how to
rebuild them, how the site is deployed, and — in the last section — what the
browser target does **not** do. The bundle-level notes live in
[`website/playground/cplus-wasm/README.md`](../website/playground/cplus-wasm/README.md);
the feasibility decision and its known limitation are recorded in
[`FEASIBILITY.md`](../website/playground/cplus-wasm/FEASIBILITY.md).

## 1. The pipeline

Four stages run per request, all inside the page:

1. **C+ lowering** — the LLVM-free part of the C+ compiler, compiled to
   WebAssembly with Emscripten (`cplus-frontend.v3.wasm` plus the
   `cplus-frontend.js` glue). It runs the rewriter, `StlTemplateLowering`,
   `RaiiLowering`, `StaticBoundsCheck`, `NonNullCheck`, RAII lowering, exception
   frames and dynamic bounds instrumentation, and emits plain **lowered C**.
   C+ headers (`.hp`) are lowered first, one at a time, and the includes are
   rewritten to the generated `.h` names.
2. **C → wasm object** — Clang built for wasm (`vendor/browsercc/clang.wasm`,
   driver `clang.js`) compiles the lowered C with a fixed `cc1` argument list
   (`compiler-flags.js`, `CC1_ARGS`) to `/tmp/cplus-main.o`.
3. **Link** — `wasm-ld` (`vendor/browsercc/lld.wasm`, driver `lld.js`) links
   that object with `cplus-runtime.wasmobj`, `mman-shim.wasmobj`,
   `safelibs-shim.wasmobj`, `datastack-tls.wasmobj`, wasi-libc from `sysroot.tar`, compiler-rt builtins,
   `libsetjmp` and libm into `/tmp/cplus-main.wasm` (`LINK_ARGS`).
4. **Execute** — the vendored browser WASI shim
   (`cplus-wasm/vendor/wasi/index.js`, `@bjorn3/browser_wasi_shim`) instantiates
   the module, wires stdin to the editor's stdin box, collects stdout/stderr and
   returns `wasi.start(instance)` as the exit code.

```mermaid
flowchart TB
  src["C+ source in the editor<br/>playground.js"]
  adapter["compiler-adapter.js<br/>window.CPlusCompiler.run()"]
  entry["cplus-wasm/compiler.js<br/>createCPlusCompiler()"]

  subgraph wasm["WebAssembly modules (page main thread)"]
    fe["cplus-frontend.v3.wasm<br/>C+ lowering frontend (Emscripten)"]
    clang["vendor/browsercc/clang.wasm<br/>Clang cc1, wasm32-wasi"]
    lld["vendor/browsercc/lld.wasm<br/>wasm-ld"]
    wasi["vendor/wasi<br/>WASI shim"]
  end

  sdk["cplus-sdk.js<br/>embedded stdlib / runtime / CTL headers"]
  runtime["cplus-runtime.wasmobj<br/>mman-shim.wasmobj<br/>safelibs-shim.wasmobj<br/>datastack-tls.wasmobj"]
  sysroot["sysroot.tar<br/>wasm32-wasi libc"]
  lowered["lowered C"]
  obj["/tmp/cplus-main.o"]
  mod["/tmp/cplus-main.wasm"]
  out["stdout / stderr / exit code"]

  src --> adapter --> entry
  sdk -. headers .-> fe
  entry --> fe
  fe --> lowered
  lowered --> clang
  clang --> obj
  runtime --> lld
  sysroot --> clang
  sysroot --> lld
  obj --> lld
  lld --> mod
  mod --> wasi
  wasi --> out
```

`run()` is exposed twice — as `run` and as `compileAndRun` — and returns
`{ success, exitCode, stdout, stderr }`. `success` is `exitCode === 0` for a
run, or "the module linked" when the playground's **Compile** action is
selected (`opts.action === 'compile'`), which stops after stage 3 and reports
the size of the generated module instead of executing it.

The page reaches the compiler through a small indirection:
`wasm-config.js` sets `window.CPLUS_WASM_CONFIG = { enabled: true, entry:
"./cplus-wasm/compiler.js" }`, and `compiler-adapter.js` dynamically imports
that entry and calls its `createCPlusCompiler()` factory. If the config is
disabled or the module fails to load, the adapter falls back to a clearly
labelled preview result and does not compile anything.

**Where it runs.** Everything above happens on the page's **main thread**: there
is no `Worker`, no `postMessage` and no background thread anywhere in
`website/playground/`. A long compile or a program that does not terminate
therefore blocks the tab (see §5).

## 2. What runs where

| Artefact | Role | Produced by |
| --- | --- | --- |
| `cplus-frontend.v3.wasm` | C+ lowering frontend: rewriter, static bounds, non-null, RAII, exception frames, dynamic bounds instrumentation | `build.sh` (Emscripten), from `compiler/Sema/*` + `src/frontend.cpp` |
| `cplus-frontend.js` | Emscripten ES-module glue for the frontend; loads the `.wasm` sidecar next to itself | `build.sh` (Emscripten) |
| `cplus-sdk.js` | Embedded tables of `stdlib/**`, `runtime/include/**` and `third_party/ctl/**` headers the browser compiles against | `build-assets.mjs`, called by `build.sh` |
| `vendor/browsercc/clang.wasm`, `clang.js` | Clang for `wasm32-wasi` (upstream browsercc build) | Pinned, hash-verified only |
| `vendor/browsercc/lld.wasm`, `lld.js` | `wasm-ld` for `wasm32-wasi` (upstream browsercc build) | Pinned, hash-verified only |
| `sysroot.tar` | Trimmed `wasm32-wasi` sysroot: crt, libc, libm, `libsetjmp`, compiler-rt | Pinned, hash-verified only |
| `cplus-runtime.wasmobj` | C+ runtime for `wasm32-wasi` | Built with `clang --target=wasm32-wasi` against `sysroot.tar`; pinned in the manifest |
| `mman-shim.wasmobj` | Small `mmap` shim, because the WASI sysroot has no usable `mmap` | Built from `src/mman_shim.c`; pinned |
| `safelibs-shim.wasmobj` | Safe-C (`*_s`) shim objects | Built from `src/safelibs_shim.c`; pinned |
| `datastack-tls.wasmobj` | `stdlib_tls_datastack` TLS definition for DataStack | Built from `libc/src/stdlib/datastack_tls.c` with `clang --target=wasm32-wasi -D_WASI_EMULATED_MMAN`; pinned. `stdlib/cplus_stl/seq_runtime.cp` is not linked (duplicate symbol). |
| `vendor/wasi/` | Browser WASI implementation that executes the linked module | Pinned (vendored, MIT/Apache-2.0) |

`build.sh` regenerates the first three and **cannot** regenerate the rest. The
split is enforced by `build-manifest.json`, which stores a SHA-256 for every
lowering source, an aggregate digest over the 181 embedded SDK headers, the
three generated artefacts, and each pinned artefact.

The download is real: `clang.wasm` is 41 MB, `lld.wasm` 22 MB, `sysroot.tar`
4.7 MB, `cplus-frontend.v3.wasm` 1.3 MB and `cplus-sdk.js` 1.9 MB — about 71 MB
on first run, served as static files from `website/`.

The browser target keeps three deliberate settings:

- `CPLUS_FORCE_NO_THREAD_BACKEND=1` in the child environment passed to the WASI
  shim (`run-wasm.js`): the browser runtime is single-threaded.
- `-mllvm -wasm-enable-sjlj` and `-lsetjmp` in the fixed flags: `setjmp`/
  `longjmp`, which C+ exception frames need, are not the default wasm path.
- `-sINITIAL_MEMORY=16777216 -sALLOW_MEMORY_GROWTH=1` for the lowering frontend.

## 3. Rebuilding the bundle

The lowering frontend is compiled from `compiler/`, so it is a **snapshot** of
the compiler at build time. A change under `compiler/Sema/**` — or a change to
the headers that go into `cplus-sdk.js` (`stdlib/`, `runtime/include/`,
`third_party/ctl/`) — does not reach the playground until the bundle is rebuilt.

```sh
./website/playground/cplus-wasm/build.sh           # rebuild, rewrite build-manifest.json
./website/playground/cplus-wasm/build.sh --check   # verify the committed bundle matches the tree
```

`build.sh` needs `em++` (Emscripten) on `PATH`, `nice -n 10 em++ …` for the
compile itself, and `node` for hashing. It records the exact versions it used
under `toolchain` in `build-manifest.json`; the committed bundle was produced
with Emscripten `7.0.5-git` (clang `24.0.0git`) and Node `v26.15.1`.

`build.sh --check` does not build anything. It re-hashes every input and every
artefact through `bundle-manifest.mjs` and fails if the committed bundle no
longer matches the tree.

### Why the sidecar version is bumped

The wasm sidecar carries a tag in its file name — `cplus-frontend.v3.wasm`. The
browser fetches it by plain path and it is loaded by the glue, so the *name* is
the only cache-buster the binary has. Whenever a rebuild changes the module,
bump `CPLUS_WASM_TAG` in `build.sh` (`v2` → `v3`) and bump the `?v=` query on
the `cplus-frontend.js` import at the top of `compiler.js` in the same commit.
The old sidecar is deleted by the script, so the bundle never ships two
versions. If the two are bumped apart, a browser that cached the old pair can
end up pairing new glue with the old module.

### A stale bundle is silent drift

Nothing fails when the committed bundle is older than `compiler/`. The
playground simply keeps running the old lowering passes while `c+` on the
command line behaves correctly — the site silently lags the compiler. That was
the root cause of [#290](https://github.com/haseeb-heaven/c-plus/issues/290):
compiler fixes did not appear on the published playground until somebody
rebuilt by hand, and there was no way to tell whether the committed bundle
matched the source tree. Fixed by making the bundle rebuildable and
hash-recorded ([#311](https://github.com/haseeb-heaven/c-plus/pull/311)) and by
running the check in CI ([#313](https://github.com/haseeb-heaven/c-plus/pull/313)).
The last such rebuild also carried the lowering fixes for #286, #287, #288, #300
and #307 into the browser.

The rule that follows: **any commit that touches `compiler/Sema/**`, the headers
under `stdlib/`, `runtime/include/`, `third_party/ctl/`, or
`website/playground/cplus-wasm/src/**` must either include a rebuilt bundle or be
known to fail `build.sh --check`.**

## 4. Deployment and CI

Two workflows, both in `.github/workflows/`:

| Workflow | Trigger | What it does |
| --- | --- | --- |
| `pages.yml` | push to `develop`, `alpha-version` or `feature/wasm-compiler` touching `website/**`, or `workflow_dispatch` | Uploads `website/` as a Pages artefact and deploys it |
| `website-tests.yml` | push to `website`, `alpha-version`, `main` touching `website/**`, or any pull request touching `website/**` | Runs the three playground suites, then the staleness gate |

The `pages` job deploys the directory as-is; there is no site build step, so a
bundle that is committed is a bundle that ships. The tests job runs, in order:

```sh
node website/tests/playground.test.mjs
node website/tests/compiler-examples.test.mjs
node website/tests/compiler-wasm.test.mjs
./website/playground/cplus-wasm/build.sh --check
```

The first two cover the page shell and each documented example; the third drives
the real WASM pipeline in Node (all playground examples, lowering diagnostics,
Clang syntax diagnostics, exit codes, repeated runs on one instance, and the
#286/#287/#307 reproducers). The last step is the staleness gate: drift between
`compiler/` and the committed bundle fails the job rather than shipping quietly.

Locally the same pipeline test runs with Node 22 or newer — that is a hard
requirement for the WebAssembly exception handling `setjmp`/`longjmp` rely on:

```sh
node website/tests/compiler-wasm.test.mjs
```

## 5. Known limits of the browser target

These are properties of the current pipeline, not bugs in it. Read them before
treating a playground `PASS` as equivalent to a `c+` `PASS`.

- **Reduced analysis.** The browser frontend runs the lowering passes plus
  token-level checks: `compiler/Sema/SourceLifetimeCheck.cpp` rejects a
  same-function use-after-release, a double release, and a one-step pointer
  alias reuse (`q = p; free(p); *q`); `compiler/Sema/SourceEscapeCheck.cpp`
  rejects a frame-local address escaping through an out-parameter (direct
  store, member store, parameter alias, cast, local pointer copy, struct/union
  field or copy, and local array elements with constant or non-constant
  indices) and returning the address of a local; `compiler/Sema/SourceBorrowCheck.cpp`
  rejects same-call write/write aliasing against a same-TU callee
  (`both(&x, &x)`, `[CPLUS-BORROW]`) and fails closed on thread creation
  (`[CPLUS-WASM]`, since the WASI target is single-threaded). Read/write
  aliasing (`fill(p, p)`) stays accepted in DEFAULT mode, matching native. The
  native Clang AST safety checks and the ownership analysis in
  `compiler/Sema/*` are not part of this path (`FEASIBILITY.md`; `build.sh`
  compiles an explicit source list that excludes `Driver.cpp`,
  `SourceManager.cpp`, the AST passes and `SemaCPlus.cpp`), so interprocedural
  and cross-TU checks stay native-only. Where the HTTP API reports
  `frontend.parity: reduced_lowering_only` for this front end, it is being
  literal: a playground PASS does not mean the native Safe-mode analysis ran.
- **Warnings are errors.** The playground's lowering path treats any C+ warning
  as a failure (`cplus-lowering.js`), matching Safe mode's default
  warnings-as-errors policy. There is no switch for `--strict`, `--legacy-c`,
  sanitizers or optimisation level: the lowering call passes `strict = 0` by
  default (a `{ strict: true }` run asks for STRICT and fails closed with a
  `[CPLUS-WASM]` diagnostic because the native AST analysis is absent) and
  `Mode::Safe`, and the `cc1` argument list is fixed. The **Compiler arguments**
  box only filters a small allowlist (`-O*`, `-g`, `-D`, `-I`, some `-W`/`-f`
  flags); anything else is reported as ignored, and `-D` applies to the C stage
  only, never to the C+ lowering stage.
- **No execution limits.** There is no wall-clock timeout, no CPU cap, no
  memory cap and no fuel metering. A program with an infinite loop hangs the
  tab until it is closed, and there is no way to cancel a run that has started.
- **No worker isolation.** Compilation and execution run on the page's main
  thread, so a long compile also blocks the UI.
- **No isolation claim.** The executed module is WASM driven only through the
  WASI imports the shim provides: stdin is the text box, stdout/stderr are
  captured buffers, and no preopened directory is passed, so filesystem calls
  fail rather than reaching a real disk. That holds because of how
  `run-wasm.js` is configured, not because of an audited sandbox — and it says
  nothing about the compiler itself, which parses untrusted source inside the
  page.
- **No threads, and memory is whatever the module asks for.** The runtime is
  forced single-threaded; wasm32 caps the address space at 4 GiB and the module
  itself fails when growth runs out.
- **Not a CI substitute.** Native-only checks, the ABI gate and the full test
  suite are unaffected by the playground; use `c+` and `tests/` for anything
  that must be proven.

## 6. The `wasm32-wasi` compiler target (CLI)

`c+` selects WebAssembly through its existing driver. The target uses the same
pinned sysroot and runtime objects as the browser pipeline, so both paths share
one ABI.

```sh
c+ --target=wasm32-wasi hello.cp -o hello.wasm
c+ --print-targets
c+ --print-target-capabilities=wasm32-wasi
c+ --print-target-capabilities=wasm32-wasi --format=json
```

Minimal documented flow (Node 22+ is the WASI preview1 host used by the tests):

```sh
printf '#include <stdio.h>\nint main(void){ printf("hi\\n"); return 0; }\n' > hello.cp
build/c+ --target=wasm32-wasi hello.cp -o hello.wasm
node tests/wasm/wasi-run.mjs hello.wasm
```

`native` (the default, also selectable as `--target=native` or the host triple)
keeps the existing behaviour. Any other name - including
`wasm32-unknown-unknown`, `wasm64`, thread/SIMD triples and component-model
requests - is rejected before compilation:
`error: unsupported target '...'`.

### 6.1 Pinned toolchain and assets

The driver locates the pinned assets in `website/playground/cplus-wasm/` in a
source tree, or in `share/cplus/wasm/` in an installed SDK, and extracts the
sysroot tarball to a content-addressed cache directory (keyed by its SHA-1).
`CPLUS_WASM_DIR` and `CPLUS_WASI_SYSROOT` override asset/sysroot discovery in
DEFAULT/LEGACY; STRICT Safe mode ignores both.

| Artefact | SHA-256 | Role |
| --- | --- | --- |
| `sysroot.tar` | `6d64fab3ad3495e7b7e2cf2eb009bfcfd55177d80d9e5711e3c7c949a89ba326` | wasm32-wasi libc/libm/crt/libsetjmp + clang-20 builtins |
| `cplus-runtime.wasmobj` | `6f0906f3f6caaced57673f14b37abe1112c26b8342c83020a3bfb00c26257a6b` | C+ runtime (bounds/arithmetic checks, exceptions) |
| `mman-shim.wasmobj` | `53cd9546e32889260ab84555b47e6dade9998720be096037ca40355da761fdc1` | calloc-backed mmap shim |
| `safelibs-shim.wasmobj` | `edaccf2c1192a85e7d3904b5e49557094a140d9318691f3cee220ae1b8b6310f` | `*_s` shim when safe libs are lowered |

The hashes are the ones recorded in
`website/playground/cplus-wasm/build-manifest.json`; the bundle staleness gate
(`build.sh --check`) verifies them. The compile driver passes
`--target=wasm32-wasi` to the resolved Clang (`findClangBinary()`), which must
support the WebAssembly target; the driver probes that before compiling and
reports which backend it used in the capability report. For non-Apple clang the
driver also requires LLVM Clang 20 or newer: the pinned sysroot/libsetjmp use
the clang-20 wasm setjmp ABI, and older upstream clang lowers `setjmp` to
emscripten-style `env.saveSetjmp` imports that no WASI host provides. An older
backend is rejected with an explicit diagnostic. If the default backend is not
compatible (for example macOS system clang), the driver searches PATH and
common LLVM locations for a compatible Clang; an explicit `CPLUS_WASM_CLANG` /
`CPLUS_CLANG` override is honoured as given and diagnosed if incompatible (CI
installs `clang-20` on the Linux jobs and uses Homebrew LLVM + `lld` on macOS).
`wasm-ld` (from LLVM's lld package) is required for the link step and its
absence is reported with a clear diagnostic. The sysroot's `lib/clang/20` resource directory and the browser's
`src/sys/mman.h` shim header are used for parity with the playground compile.

### 6.2 Target contract

- **ABI / runtime:** WASI preview1 (snapshot 1), 32-bit linear memory, static
  linkage to wasi-libc, `libsetjmp`, libm, the pinned C+ runtime objects and
  clang builtins. Output is a standalone `.wasm` module.
- **Execution:** `c+ --target=wasm32-wasi ...` builds only. `c+ run` is
  rejected for the target; run the module with a WASI preview1 host, for
  example the Node runner used by the tests:
  `node tests/wasm/wasi-run.mjs hello.wasm`.
- **I/O and environment:** standard streams and exit status work through WASI.
  Filesystem access exists only through host-granted preopens; the CLI test
  runner grants none, and the browser shim grants none either. Sockets/network
  are not provided by the pinned sysroot. The WASI capability model is a host
  policy, not a C+ compiler guarantee.
- **Standard library services:** allocation (`malloc`/`calloc`/`free`, C+
  managed allocation), strings, `getenv` and `time()` work. `clock()` is not in
  the trimmed sysroot and fails at link time with `undefined symbol: clock`.
  Standard-library facilities outside the pinned sysroot fail at compile or
  link time rather than being emulated.
- **Threads:** unsupported. The sysroot's `pthread_create` is a compile-time
  static assertion ("This mode of WASI does not have threads enabled"), so a
  threaded program fails to compile deterministically instead of silently
  behaving differently.
- **Sanitizers:** the pinned WASI sysroot ships no sanitizer runtime. The
  implicit Safe-mode default is dropped for this target; an explicit
  `--sanitize=` other than `none` is rejected with a clear error.
- **`--auto-runtime`:** unsupported (the pinned WASM runtime lacks the
  trap-handler symbol); rejected at the driver instead of failing at link.
- **`-c`, `-fsyntax-only`, `-E`:** supported. Default output for a link build
  without `-o` is `a.wasm`.

### 6.3 Safety semantics on `wasm32-wasi`

The C+ front end (rewriter, RAII, STL/template lowering, static bounds,
non-null, dynamic bounds instrumentation) and the AST safety/ownership analysis
run **before** target lowering, so they apply to the WASM target exactly as
they do natively. `--strict` stays fail-closed: a program rejected by STRICT
natively is rejected for WASM with the same diagnostic (checked in
`tests/wasm/run.sh`).

Runtime checks that stay active in the module: `__cplus_bounds_check` and the
checked-arithmetic runtime helpers. A violation prints the C+ diagnostic and
traps the module; because a WASI trap is a host event, the process exit status
is host-defined (the test runner reports 70) instead of the native `SIGABRT`
status. Sanitizer-backed runtime assertions (UBSan/ASan) are *not* available on
this target; the compiler rejects selecting them rather than claiming parity.

What is guaranteed, and how it is evidenced:

| Guarantee | Native | Browser WASM | CLI `wasm32-wasi` |
| --- | --- | --- | --- |
| C+ lowering, static bounds/non-null checks | yes | yes | yes |
| Clang AST safety + ownership analysis | yes | **no** (bounds/non-null/lifetime/escape/alias token checks only) | yes |
| STRICT fail-closed mode | yes | no (fixed Safe lowering) | yes |
| Dynamic bounds / checked arithmetic runtime checks | yes | yes | yes |
| UBSan/ASan runtime sanitizers | backend-dependent | no | **no**, rejected |
| Threads | yes | no | no, compile-rejected |
| Host sandbox (FS/network isolation) | OS process | WASI shim (no preopens) | WASI host policy |

This is not a claim of full memory safety, POSIX compatibility or an audited
sandbox. It is the set of checks that `tests/wasm/run.sh` demonstrates.

### 6.4 Reproducible builds and tests

By default the driver maps the generated lowered-C temp name and the sysroot
directory to stable names in debug info, so two clean builds with the same
output path produce byte-identical `.wasm` modules in both `--debug` and
`--release` modes (`reproducible` and `reproducible--release` checks below).
The output filename itself is recorded in the module's name section, so compare
builds that use the same `-o` name.

```sh
CPLUS_BIN=build/c+ sh tests/wasm/run.sh
```

The suite builds every shared native/WASM conformance case twice, runs both,
and compares stdout, exit status and diagnostics. It also covers negative
target/sanitizer/`--auto-runtime`/`run`/`threads` configurations, STRICT
rejection parity, capability reporting (text and JSON), reproducible rebuilds,
and a bounded check that a non-terminating module can be terminated by the
host. Cases are reported as `PASS`, `FAIL` or `UNSUPPORTED`; `UNSUPPORTED` is
never counted as a pass. CI runs this step on the macOS and Ubuntu compiler
jobs (`tests/wasm/run.sh`).


## 7. The `wasm32-emscripten` browser target (CLI)

`c+` treats the browser as a first-class target next to `native` and
`wasm32-wasi`: the driver lowers C+ to C, compiles it with Emscripten and links
a complete browser module with the SDL3 and WebGPU ports enabled.

```sh
c+ --target=wasm32-emscripten app.cp -o app.html   # app.html + app.js + app.wasm
c+ --target=wasm32-emscripten app.cp -o app.js     # JS module + wasm sidecar
c+ --target=wasm32-emscripten -c app.cp -o app.o   # compile only
c+ --print-targets
c+ --print-target-capabilities=wasm32-emscripten
c+ --print-target-capabilities=wasm32-emscripten --format=json
```

A link build without `-o` writes `a.html`. Serve the generated page over HTTP
(`file://` cannot load the module), or run the emitted `.js` under Node when
the program needs no browser DOM. `wasm32-unknown-emscripten` is accepted as an
alias of the target name.

### 7.1 Toolchain

The target drives Emscripten: `emcc` compiles each translation unit as C and
`em++` links, because the emdawnwebgpu port links a C++ runtime. Emscripten
**>= 4.0.10** is required — the first release that ships both ports the target
compiles against:

| Port / flag | Used by |
| --- | --- |
| `-sUSE_SDL=3` | `window.hp`, `graphics.hp`, `input.hp`, `gui.hp`, `gfx_sdl3.hp`, `gfx_nuklear.hp` |
| `--use-port=emdawnwebgpu` | `stdlib/webgpu.hp` (`<webgpu/webgpu.h>` C API) |

Resolution order for `emcc`: `CPLUS_EMSCRIPTEN` (an emcc executable or a
directory containing it; ignored in STRICT like the other environment
overrides), `EMSDK` (`upstream/emscripten/emcc`), `PATH`, then
`/opt/homebrew/bin`, `/usr/local/bin`, `/usr/bin`. Before any lowering the
driver checks the version and runs `emcc --show-ports`; a missing, broken or
too-old toolchain, or one without either port, is reported as
`error: target wasm32-emscripten toolchain unavailable: ...` (or the port
name) instead of failing later inside Emscripten. Emscripten downloads a port
on first use into its own sysroot cache, so an offline machine needs the ports
previously built.

### 7.2 Target contract

- **Front end:** the same LLVM-free C+ lowering, static bounds/non-null checks,
  STRICT gate and dynamic bounds instrumentation as native. `--strict`,
  `--emit-c`, `-c` and `-E` work as on the other targets.
- **Backend:** `emcc` compiles each lowered C translation unit. The C+ runtime
  is compiled for the Emscripten sysroot from `runtime/cplus_runtime.c` on each
  link (the pinned `wasm32-wasi` runtime objects use the WASI ABI and are not
  linked), and the module is linked by `em++` with both ports,
  `-sALLOW_MEMORY_GROWTH=1` and `-DSTDLIB_ALIGN_DEFAULT=8u` (Emscripten's
  dlmalloc returns 8-byte aligned blocks on wasm32; the checked allocator
  verifies that default against the real allocator).
- **Rejected options:** `run` (`c+ run` would need a browser), runtime
  sanitizers, `--auto-runtime`, and `-pthread` — the target is single-threaded,
  so a page needs no `SharedArrayBuffer` or COOP/COEP headers.
- **Capabilities:** `--print-target-capabilities=wasm32-emscripten` reports the
  resolved `emcc`/`em++` paths, version banner, port availability and the
  capability matrix (lowering, analysis, bounds/null checks, SDL3, WebGPU,
  WebGL, DOM APIs; threads/sanitizers/SIMD/wasm64/component model unsupported;
  filesystem and network partial). The JSON form uses the same
  `cplus.target-capabilities/1` schema as the other targets.

### 7.3 WebGPU from C+

`stdlib/webgpu.hp` (included as `<cplus/webgpu.hp>`) is the C+ binding for
WebGPU. It includes `<webgpu/webgpu.h>` when present — the emdawnwebgpu port
provides it for this target, and a native build can supply Dawn or wgpu-native
instead — and exposes the full `wgpu*` C API directly to C+ alongside a small
facade:

- `webgpu_instance` — RAII ownership of a `WGPUInstance` (`valid()`,
  `native()`, `process_events()`, `wait(future, timeout_ns)`, `drop()`).
- `webgpu_request_adapter()` / `webgpu_request_device()` — fill the callback
  info with `WGPUCallbackMode_AllowProcessEvents` and return the `WGPUFuture`.
- `webgpu_string()` / `webgpu_string_length()` / `webgpu_string_equals()` —
  `WGPUStringView` construction and comparison.
- `webgpu_backend_name()` — printable `WGPUBackendType` name.

A C+ program uses the browser's WebGPU API with no JavaScript:

```c
#include <cplus/webgpu.hp>
webgpu_instance instance = webgpu_instance();
if (instance.valid()) { /* wgpuCreateInstance succeeded */ }
instance.drop();
```

### 7.4 Header coverage

Every stdlib graphics/GUI header is built with `--target=wasm32-emscripten`
by `tests/wasm-emscripten/run.sh` (one probe per header, in
`tests/wasm-emscripten/probes/`). A probe that only links needs a browser DOM
and is reported as `LINK`, never as a pass; DOM-free probes also execute under
Node and their stdout is compared with `<name>.expected`.

| Header | Builds (emscripten) | Executed in Node | Browser render | Notes |
| --- | --- | --- | --- | --- |
| `gfx_sdl3.hp` | yes | no (needs DOM) | **verified** | `tests/wasm-emscripten/browser-render.sh`: headless Chrome reads back `inside=200,60,30 bg=16,24,32` from the canvas |
| `window.hp` | yes | no (needs DOM) | not machine-verified | opens an SDL3 canvas window |
| `graphics.hp` | yes | no (needs DOM) | not machine-verified | SDL3 renderer and surface readback |
| `input.hp` | yes | **yes** | — | `input pumped=0 keys=1 buttons=0 left=0` |
| `gui.hp` | yes | no (needs DOM) | not machine-verified | needs `nuklear.o` + `stb.o` support objects |
| `gfx_nuklear.hp` | yes | no (needs DOM) | not machine-verified | needs `nuklear_gui_backend.o` + `nuklear.o` + `stb.o` |
| `audio.hp` | yes | linked; `audio context=0` | not machine-verified | needs `miniaudio.o`; miniaudio's WebAudio context needs a page |
| `gameeng.hp` | yes | **yes** | — | deterministic world logic |
| `scene3d.hp` | yes | **yes** | — | scene graph + transform math |
| `webgpu.hp` | yes | **yes** | not machine-verified | emdawnwebgpu: `webgpu valid=1 label=1 empty=1 backend=webgpu`; GPU drawing not exercised |

The support objects for the vendored C libraries (`third_party/stb`,
`third_party/nuklear`, `third_party/miniaudio`, `stdlib/nuklear/`) are built
once with `emcc` by the test script and passed to the link, the same way the
native build links `libstb.a`/`libnuklear.a`/`libminiaudio.a`.

```sh
CPLUS_BIN=build/c+ sh tests/wasm-emscripten/run.sh       # WASM_EMSCRIPTEN 22 16 0 6
CPLUS_BIN=build/c+ sh tests/wasm-emscripten/browser-render.sh   # BROWSER_RENDER PASS
```

The first line is the recorded run on macOS arm64 with Emscripten 7.0.5-git:
22 cases, 16 PASS, 0 FAIL, 6 LINK-only. The browser check is separate because it
needs Chrome; it prints `BROWSER_RENDER UNSUPPORTED` and exits 0 when Chrome
or the toolchain is absent.

### 7.5 Known limits

- **Threads:** unavailable. The target is single-threaded (no `-pthread`, no
  SharedArrayBuffer/COOP-COEP requirement). Unlike `wasm32-wasi`, whose libc
  header rejects `pthread_create` at compile time, the Emscripten sysroot
  declares the pthread symbols: a threaded program builds and links but its
  `pthread_create` fails at run time, so threading is not usable on this target.
- **Sanitizers / `--auto-runtime`:** unavailable and rejected at the driver;
  the Emscripten sysroot has no sanitizer runtime.
- **Browser-only execution paths:** window, renderer, Nuklear UI and WebAudio
  need a document/event loop. They compile and link, but this repository's
  automated evidence for them is the link step plus the `gfx_sdl3` canvas
  readback above; the other DOM probes have no automated browser run yet.
- **WebGPU drawing:** header and instance creation are covered; a full
  adapter/device/pipeline render is not exercised by CI.
- **Filesystem and network:** Emscripten MEMFS in memory (persistence needs
  IDBFS) and the browser fetch/WebSocket APIs — no raw sockets.
- **Playground bundle:** `stdlib/webgpu.hp` is a new SDK header, so the
  committed browser bundle (`website/playground/cplus-wasm/`) must be rebuilt
  with `build.sh` whenever stdlib headers change, exactly as §3 describes.

---

