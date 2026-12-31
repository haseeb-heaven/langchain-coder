# Limitations and honest status (cross-platform)

> **Experimental alpha — not production-ready.** C+ 0.5.0-alpha provides
> compiler- and runtime-assisted checks for supported patterns, but it is
> **not memory-safe in every situation**. Do not represent it as
> production-grade memory safety.

C+ is a small, working feature layer over C, not a complete new language
implementation. It lowers to plain C and reuses the host C compiler, Clang AST
checks and the host CRT. This page is the single consolidated statement of what
is implemented, what is partial, and what is out of scope on each platform.
Where a guarantee depends on a runtime check, the check is named.

Evidence in this page is either a local run on this macOS arm64 host or a CI
job definition. A CI job that has not been observed is labelled CI-ONLY, never
"passing". Older notes cite line numbers in a previous revision of this file;
use the section names below, not those stale line numbers.

## 1. Compile and runtime support matrix

| Target | Compile | Runtime | Status / evidence |
| --- | --- | --- | --- |
| macOS arm64 | yes | yes | Locally executed and in CI (`macos-arm64-cplus`, `macos-arm64` portability). System `/usr/bin/clang` (Apple clang 16.0.0) remains the default local backend; SDK `MacOSX.sdk` 15.2. See [PR32 evidence](abi/PR32_LIBC_PORTABILITY.md). |
| macOS x86-64 | yes (CI release) | yes (CI release smoke) | The release workflow builds, packages and runs a packaged plain-C and C+ program on `macos-15-intel` (release dry run 51681272179); the job uses the runner's Homebrew `llvm@22`. |
| Linux x86-64 | yes (CI) | yes (CI) | `compiler` (`linux-x86-64-cplus`), `libc-crt` (`linux-crt`, `asan-libc-crt`, `stdlib-deep-family-integration`) and `libc-portability` Linux jobs are the evidence. |
| Linux arm64 | yes (CI release/compiler jobs) | yes (CI compiler job) | `linux-arm64-cplus` in the compiler workflow and the release matrix cover it; treat unsupported modules/sanitizers per §2 rather than assuming parity with x86-64. |
| Windows x86-64 | yes (release workflow) | yes (release workflow smoke) | `release.yml` / `release-assets.yml` `windows-x86_64` builds `c+` against the official clang+llvm 20.1.8 archive, runs the SDK smoke step and executed the packaged plain-C and C+ programs on `windows-2022` (release dry run 51681272179); a Windows `.zip` is published only from a green job. `windows-compile-only` in `libc-portability.yml` remains a compile-only PE probe with no runtime claim. See §3. |
| Windows arm64 | yes (release workflow) | yes (release workflow smoke) | Same pipeline on `windows-11-arm`, using the runner's preinstalled LLVM 22.1.8; the packaged plain-C and C+ programs ran in the same dry run. The `.zip` is published only from a green job. |
| Windows x86 (32-bit DLL) | script only | unverified | DLL build script exists; no ABI/live-game proof. See [STATUS](STATUS.md). |
| wasm32-wasi (CLI `--target=wasm32-wasi`) | yes (local evidence; CI step added, CI-ONLY) | yes, under a WASI preview1 host | Uses the pinned `sysroot.tar` and wasm runtime objects shared with the browser pipeline. C+ lowering, AST/ownership analysis and STRICT mode run before target lowering; sanitizers and threads are unsupported and rejected. See §2a and [WEBASSEMBLY](WEBASSEMBLY.md) §6. |
| Browser playground (WASM) | yes (CI website job) | yes (browser WASI shim) | Lowering plus token-level checks (bounds, non-null, same-function use-after-release/double-free, out-parameter and local-array-element escape, local-address return, same-call write/write alias; threads fail closed); no Clang AST/ownership analysis, no STRICT (strict requests fail closed); see [WEBASSEMBLY](WEBASSEMBLY.md) §5. |

The backend is resolved by `findClangBinary()` in
[Driver.cpp](../compiler/Driver/Driver.cpp). `CPLUS_CLANG` overrides it in
DEFAULT/LEGACY; STRICT Safe mode deliberately ignores environment overrides so
a stub backend cannot bypass a safety gate. LLVM/Clang development packages are
needed to build the driver, not to run programs it produces.

## 2. Sanitizers: exact caveats

`c+ --sanitize=LIST` accepts `none`, `address` (ASan), `undefined`
(UBSan), `memory` (MSan), `thread` (TSan), `leak` (LSan), `cfi`, `integer`.
Incompatible combinations are rejected before any compilation
(`address+thread`, `address+memory`, `thread+memory`, `leak` with
address/thread/memory, `cfi` with memory/thread). An explicitly requested
sanitizer is accepted only after a compile-**and-run** probe prints the
expected diagnostic; a successful compile alone is not enough. See
[CAPABILITIES](CAPABILITIES.md).

On this host (macOS arm64, selected backend `/usr/bin/clang`, Apple clang 16):

- **ASan driver is unsupported here.** The driver probe rejects every
  `--sanitize=address` build with
  `error: sanitizer 'address' is not supported by the selected backend`; no
  executable is produced and no pass is claimed. Invoked directly, that
  clang's ASan runtime aborts even for `int main(void){return 0;}` with
  `AddressSanitizer: CHECK failed: sanitizer_malloc_mac.inc:189`. Homebrew
  clang 23.1.6 works locally **only** with an explicit
  `-isysroot /Library/Developer/CommandLineTools/SDKs/MacOSX.sdk`; without it
  the default `MacOSX27.sdk` is absent and linking fails. That is a toolchain
  workaround for local evidence, not a language guarantee. See
  [ASAN_AUDIT](libc/ASAN_AUDIT.md).
- **TSan interceptors fail on Apple clang 16.** The runtime requires
  `DYLD_INSERT_LIBRARIES=.../libclang_rt.tsan_osx_dynamic.dylib`; without it the
  probe reports `Interceptors are not working` and aborts. The driver probe
  therefore rejects `thread` on the selected backend. TSan is run separately
  in Linux CI. Homebrew clang 23 + `-isysroot` detects races locally. See
  [libc COVERAGE](libc/COVERAGE.md).
- **MSan** is rejected by the compiler on this host; it is expected available
  only on Linux x86-64. **LSan** and **CFI** are unsupported by the selected
  backend. **UBSan** and `integer` work and are the only sanitizer backstops
  claimed locally.
- On Windows the driver's implicit UBSan default is off: the official LLVM
  Windows packages ship no linkable UBSan runtime (the x64 archive's runtime
  misses its `dbghelp` imports; the arm64 package omits
  `clang_rt.ubsan_standalone.lib`). An explicit `--sanitize=` still goes
  through the compile-and-run capability probe and is rejected when the
  backend cannot provide it.
- The Agent 2 sanitizer matrix recorded 72 builds attempted, 27 executed,
  23 PASS, 4 FAIL (`--sanitize=integer` unsigned overflow in runtime hashing),
  45 rejected as UNSUPPORTED; 0 of 9 selected tests ran under ASan. See
  [SANITIZER_MATRIX](../tests/stdlib/agent2/SANITIZER_MATRIX.md).

Dynamic indices into fixed-size arrays are checked by C+ itself, not by a
sanitizer: safe builds insert `__cplus_bounds_check` after static analysis.
`c+ -fsyntax-only` produces no executable and `--legacy-c` inserts no checks. A clean
UBSan run is not a memory-safety proof.

## 2a. WebAssembly target (`wasm32-wasi`)

`c+ --target=wasm32-wasi` produces a WASI preview1 module with the pinned
sysroot/runtime objects from `website/playground/cplus-wasm/`
([WEBASSEMBLY](WEBASSEMBLY.md) §6). The compiler keeps its safety analysis in
front of target lowering, so C+ lowering, static bounds/non-null diagnostics,
AST safety/ownership analysis and STRICT mode apply to this target. Evidence is
the shared native/WASM conformance suite `tests/wasm/run.sh` (CI step added;
local PASS recorded in the #438 PR).

What is **not** available on `wasm32-wasi`:

- **Sanitizers.** The pinned WASI sysroot has no UBSan/ASan runtime. The
  implicit Safe-mode default is dropped; an explicit `--sanitize=` other than
  `none` is rejected (`runtime sanitizers are not supported for target
  wasm32-wasi`). Runtime bounds and checked-arithmetic traps still work through
  the C+ runtime objects.
- **Threads.** The sysroot rejects `pthread_create` at compile time with a
  static assertion ("This mode of WASI does not have threads enabled"); no
  thread profile, atomics-based concurrency or data-race guarantee is claimed.
- **`--auto-runtime`.** The pinned WASM C+ runtime has no auto-runtime trap
  handler, so the flag is rejected at the driver.
- **`c+ run --target=wasm32-wasi`.** Build the module and run it with a WASI
  preview1 host (the tests use Node, `tests/wasm/wasi-run.mjs`).
- **Filesystem / network.** Only WASI preview1 preopens granted by the host
  are available; the test runner grants none. Sockets are not in the pinned
  sysroot. WASI isolation is a host policy, not a compiler guarantee.
- **Raw targets.** `wasm32-unknown-unknown`, `wasm64`, SIMD, threads and the
  component model are rejected by `--target=` and listed as unsupported by
  `--print-target-capabilities=wasm32-wasi`.
- **Backend version.** The pinned sysroot/libsetjmp use the clang-20 wasm
  setjmp ABI, so non-Apple LLVM Clang must be 20 or newer; older backends are
  rejected with a clear diagnostic instead of emitting emscripten-style setjmp
  imports. CI installs `clang-20` on Linux for this target.

A WASI runtime trap (bounds or overflow failure) terminates the module; the
host-defined exit status differs from the native `SIGABRT` status, so
conformance compares "non-zero + diagnostic", not the numeric code. Debug and
release builds are reproducible for a fixed output path
(`tests/wasm/run.sh`).

## 3. Windows PE: compile-only vs runtime

- The [libc-portability](../.github/workflows/libc-portability.yml) job
  `windows-compile-only` records toolchain versions and compiles a trivial C
  source to a PE `.exe`. It states explicitly that runtime is NOT TESTED and
  never invokes the game or Wine. The full release workflows
  (`release.yml`, `release-assets.yml`) have separate `windows-x86_64` /
  `windows-arm64` jobs that build `c+`, compile and execute the SDK smoke
  programs and publish the `.zip` only from a green job; both executed the
  packaged C and C+ smoke programs in release dry run 51681272179.
- Local MinGW GCC 16.2.0 produces a PE `.exe` (compile PASS), but the libc+
  headers do not compile under MinGW (`sigset_t` errors), so a Windows libc+
  link is not available. See [PR32](abi/PR32_LIBC_PORTABILITY.md) §2–3.
- A host-specific runtime result does exist: Highball/Wine engine
  `x64-crossover26.3-r27` runs genuine PE32+ apps when
  `libwinpthread-1.dll` and `libgcc_s_seh-1.dll` sit beside the exe and the
  bottle state is clean. Eight real C+ apps produced identical marker lines
  on macOS arm64 and Windows PE32+
  (`CROSS_PROOF 58 58 0`; [proof](../proof/real_apps_cross_platform/)). This
  is evidence for that host/engine pair only, **not** for all Windows
  configurations, and it does not upgrade the CI job to a runtime gate.

## 4. BSD / glibc feature-macro differences

The installed header [cplus_libc.h](../libc/install-include/cplus_libc.h)
defines `_POSIX_C_SOURCE 200809L` when neither `_WIN32` nor the macro is
already defined. Several APIs are host-dependent and are guarded rather than
emulated silently:

- `timespec_get`, `clock_gettime`, `nanosleep` are declared only when
  `!_WIN32` and the glibc feature macros `__USE_POSIX199309` / `__USE_ISOC11`
  (or a non-glibc libc) allow them.
- `qsort_r` has incompatible BSD/macOS and glibc argument orders. The wrapper
  uses the BSD order on macOS/BSD and a trampoline on glibc; on an unknown ABI
  it refuses the call rather than guessing the order. See
  `libc/src/stdlib/stdlib_extra6.c`.
- `memset_explicit` has two mutually exclusive implementations: the host one
  and a vendored LLVM one guarded by
  `#if !defined(__GLIBC__) && !defined(CPLUS_C23_HOST_HAS_MEMSET_EXPLICIT)`.
  The guard avoids a duplicate-provider link collision.
- `strlcpy` / `strlcat` delegate to the host BSD functions (present on macOS);
  they are C23 additions, not portable ISO C17.
- `signal()` restart semantics differ between BSD and SysV; handlers must be
  async-signal-safe, and `sigaction` is preferred in multithreaded programs.
- C11 `_Generic` macros in `<stdatomic.h>` / `<tgmath.h>` are used through the
  host header. No fake `cp_*` linkable symbol is invented for a type-generic
  macro; compile-only consumer tests cover that pattern.

## 5. libcurl version floor and C+ fallback

`stdlib/http.hp` links libcurl 8.7.1 via `pkg-config`; it is never vendored.
The protocol-policy setopt uses `CURLOPT_PROTOCOLS_STR` /
`CURLOPT_REDIR_PROTOCOLS_STR`, available only when
`LIBCURL_VERSION_NUM >= 0x075500` (libcurl 7.85.0). Below that floor the C+
(`cp`) fallback branch uses the legacy `CURLOPT_PROTOCOLS` /
`CURLOPT_REDIR_PROTOCOLS` long mask `CURLPROTO_HTTP | CURLPROTO_HTTPS`. Both
branches fail closed with `CPLUS_EXIT_UNSUPPORTED` if setopt fails. See
[http.hp](../stdlib/http.hp) and the provenance record in
[DEPENDENCY_PROVENANCE](libc/DEPENDENCY_PROVENANCE.md). On this host libcurl
development files are absent, so HTTP modules have static source inspection
only and no runtime safety claim.

## 6. No macOS-only hack may leave Linux/Windows broken

- The `#ifdef __APPLE__` branch in `findClangBinary()` only prefers the system
  clang because it resolves the installed SDK. It does not change generated
  code, C ABI or checks; the generic PATH and compiled-in candidates remain.
- The Homebrew clang 23 + `-isysroot` ASan path is local evidence only. Never
  gate a safety feature on it, and never add an Apple-only `#ifdef` that
  removes a bounds/lifetime check or alters a struct layout elsewhere.
- C ABI is fixed: raw pointers stay one word; metadata is out-of-band. No
  platform-specific fat pointer, tag or calling-convention change is allowed.
- Any change must be re-verified on Linux x86-64 CI and the Windows
  compile-only job; a green macOS run alone is not a portability claim.

## 7. Language and safety limits (condensed)

Supported: ordinary C passthrough; `resource struct` with `T_drop`;
scope-exit and pre-`return` cleanup; `cplus_move`; compile-time copy rejection;
managed allocation with double/invalid release detection; known-extent bounds
checks; `.len`; `auto` (`__typeof__`); `.cp`/`.hp`; format-free `print`/`scan`;
default arguments; simple range-`for`; lightweight classes/method sugar;
mutex primitives; `--legacy-c` compatibility (unsafe).

**Resource destruction state and exceptions (issue #380):** a second explicit
destructor call on the same still-destroyed object, and use, move, borrow,
field access or return after explicit destruction, are diagnosed (fatal warning
in the default safe mode, error in `--strict`) until the binding is validly
re-initialised by an assignment, an address passed to a re-init call, or a
member call. Destroys in mutually exclusive `if`/`else`, `switch` or
returning-branch arms are one destroy per path and keep the runtime
drop-state guard for exactly-once cleanup. C+ exceptions remain `setjmp`/
`longjmp`: **no destructor runs during propagation**, and the compiler does not
claim otherwise. In SAFE/STRICT mode a direct `throw` or call to a same-TU
throwing helper (including transitive calls) that can bypass a live owner's
cleanup is rejected; an unresolved function-pointer call or an `extern`/cross-TU
call is rejected in `--strict` (DEFAULT stays permissive for those, issue #47).
There is no user-facing non-throwing contract, so the only accepted proof is a
same-TU definition with no throw. Runtime evidence: 50 cases in
`tests/compiler/raii_cleanup/run_suite.py`; conformance in
`tests/spec_conformance/sections/s04-resources` and `s07-exceptions`. The
generated `cplus_exception_*` runtime declarations are whitelisted in STRICT;
a user declaration or definition of those reserved names is still rejected.

**Ownership/lifetime residuals (issue #407, parent #289):** the audit suite
`tests/compiler/ownership_lifetime/run_suite.py` pins one positive and negative
reproducer per gap in DEFAULT, STRICT and LEGACY mode. Current guarantee levels:

| Gap | DEFAULT | STRICT | Classification |
| --- | --- | --- | --- |
| Stale cross-TU handle after allocator address reuse | silent (note only) | `check` and `build` fail closed (`[CPLUS-FFI]` and release of unknown-provenance pointer) | UNSUPPORTED-BY-DESIGN (needs generation metadata; STRICT fails closed) |
| Single-call exclusivity (`both(&x,&x)`, `both(p,p)` with both slots written) | rejected | rejected | FIXED |
| Cross-statement write through two alias spellings of one object | accepted | rejected | STRICT opt-in (full borrow intervals unsupported) |
| Read/write alias of one object (`fill(p,p)`) | accepted | rejected | FIXED (STRICT single-call) |
| Local address escaping through an out-parameter member (`out->f = &local`, `arr[i].f = &local`) | rejected | rejected | FIXED |
| Out-parameter escape through an alias of the out-parameter, a cast, a conditional arm, a decayed local array, `&local.field`, a local pointer copy, or a copied local struct | rejected | rejected | FIXED (round 2) |
| Out-parameter escape laundered through a local array element (`slot[0] = &local; *out = slot[0]`) | rejected | rejected | FIXED (round 4) |
| Same-TU UAF through alias, integer round-trip, union, or out-parameter | rejected | rejected | FIXED |
| Same-TU UAF or double free through a struct/union value copy (`struct S b = a;`, `b = a;`) | rejected | rejected | FIXED (#883) |
| Use or release of the pre-`realloc` pointer outside the checked realloc-NULL failure branch | rejected | rejected | FIXED (round 2; the checked failure branch is accepted) |
| Cross-TU free of a sibling input | rejected | rejected (per-TU FFI gate) | FIXED |
| `cplus_release` of a pointer with unknown provenance (`extern void *saved; cplus_release(saved);`) | accepted (note) | rejected | FAIL-CLOSED in STRICT (plain C `free` stays a note for C-interop buffers) |
| Unknown-provenance `cplus_release` through a local function-pointer variable or a same-TU helper that releases its argument | accepted (note / no diagnostic) | rejected | FAIL-CLOSED in STRICT (round 2) |
| Loop-carried double release (`for (...) free(p)` with `p` not rebound) | static check accepts; runtime traps `CPLUS_EXIT_DOUBLE_FREE` (104) | same | RUNTIME-CHECKED (static pass is not a loop fixpoint) |
| Unresolved external function with pointer effects | accepted (no diagnostic) | rejected by `c+ check --strict`; `--strict` build discloses with `[CPLUS-MULTITU]` | PARTIAL |
| Resource destructor across translation units | runs once in the defining TU | `check` fails closed on the unresolved callee | FIXED (STRICT per-TU) |
| Out-parameter escape through local copies (two steps), integer round-trip, or local struct/union field read | rejected | rejected | FIXED (round 3) |
| Out-parameter escape through a dynamic-index local array element holding the address | rejected | rejected | FIXED (round 5) |
| Conditional leak on early return, error branch or loop exit | advisory note (`possible memory leak`) | rejected | FIXED (STRICT) |
| Conditional leak through `switch` / `goto` paths | advisory note (`possible memory leak`) | rejected | FIXED (STRICT; forward `goto`/label, switch arms) |
| Pointer escape through `varargs` or callback passed to an unresolved external | accepted (no diagnostic) | rejected (`[CPLUS-FFI]`) | PARTIAL |
| Cross-TU function that stores a caller pointer (sibling input) | accepted | rejected (`[CPLUS-FFI]`) | PARTIAL |

A pointer still has one word and no generation tag, so a stale handle that
crosses a translation unit after the allocator reuses its address cannot be
soundly rejected in DEFAULT mode; `docs/NULLABILITY_AND_OWNERSHIP.md` §2 and
[known gaps](../tests/known_gaps/README.md) record the limitation. C+ still does
not provide a complete borrow checker, typed lifetimes, or general memory
safety.

**Round 2 audit (2026-12-25, issue #407):** the same suite now pins 62 cases.
Confirmed gaps fixed: (a) the out-parameter escape check now follows local
aliases of the out-parameter and local variables holding `&local`, and looks
through casts, conditional arms, member/array address steps, decayed local
arrays and copies of a local struct whose field points at a frame-local;
(b) using or releasing the pre-`realloc` pointer is rejected (`stale pointer
… superseded by realloc`) except inside a branch where the realloc result was
proven NULL (`if (!grown) free(buf);`), so the documented checked-realloc
pattern still compiles; (c) STRICT rejects `cplus_release` of unknown
provenance through a local function-pointer variable or a same-TU helper whose
free-effect summary releases that parameter. Confirmed remaining limits:
dataflow through memory (a local array element caching `&local`) is accepted
in both modes; a loop-carried double release is caught by the runtime
double-free guard rather than the static pass; the borrow model still rejects
only single-call write/write aliasing (see
[spec/models/borrow-exclusivity.md](spec/models/borrow-exclusivity.md) §6 for
the soundness/compatibility analysis).

**Round 3 audit (2026-12-25, issue #407):** the out-parameter escape
check now resolves the address of a frame-local through local copies (a
two-step `r = q` chain), integer round-trips (`uintptr_t u = (uintptr_t)&local;
*out = (int *)u`), conditional arms, and a local struct/union field that was
assigned `&local`. Direct storage through a local array element
(`slot[0] = &local; *out = slot[0]`) is still not tracked because that needs
memory dataflow. The token-level flow pass records the position of every
return, so an allocation still live at a function exit reached after the
allocation is reported as a `possible memory leak` advisory note (a definite
leak remains an error). `if (!p) return ...` / `p == (T *)0` / `(typedef)0`
paths are treated as null and are not reported. `switch` and `goto` still
kill the token-level path facts conservatively, so a conditional leak through
those edges is not detected. Passing a frame-local's address through a
variadic argument or a callback to an unresolved external function is accepted
in DEFAULT and fails closed in STRICT through the existing FFI gate; the same
holds for a sibling-TU function that stores a caller pointer. Exclusive
mutable borrow is enforced for one call that receives the same object twice:
read/write overlap (`fill(p, p)`) is rejected in STRICT, and cross-statement
write through a different alias spelling is rejected in STRICT; full borrow
intervals remain unsupported (see
[spec/models/borrow-exclusivity.md](spec/models/borrow-exclusivity.md) §6).
**Round 5 fixes (CPLU-114):** the out-parameter escape check now treats a
dynamic index into a frame-local pointer array as possibly selecting any
element (`escape_out_dynamic_array` rejected). Same-call read/write aliasing
(`fill(p, p)`) is rejected in STRICT, matching write/write exclusivity.
Conditional leaks are an error in STRICT, and the flow walker now models
`switch` arms, `break`, and forward `goto`/label edges. One level of same-TU
callee write effects is followed by the data-race check. The full regression
suite is `tests/compiler/ownership_lifetime/run_suite.py` (86 cases, including
the round 3–5 cases).

**Mode honesty for 0.3.3-alpha:** Safe mode is the default and warnings are
errors by default in Safe mode. `--strict` is the fail-closed mode: it rejects
unverified operations rather than warning. `--default` remains available for
compatibility/diagnostics and is **not** a promise that every unverified
operation is safe. `--legacy-c` disables C+ safety analysis apart from explicit
compatibility behavior and is not safe code.

Not implemented / not complete: implicit member access in method bodies (name
fields as `this->field`; a bare field name is an ordinary identifier that
resolves to file scope, so it is rejected when no such symbol exists — see
[#323](https://github.com/haseeb-heaven/c-plus/issues/323)); full Rust-style
borrow checking, typed
lifetimes, sound aliasing/exclusivity rules; general temporal safety and UAF
detection; data-race verification or a verified lock discipline; cross-TU
resource registration (free effects of sibling inputs in one invocation are
summarized; raw pointers passed as arguments are not tracked); inheritance,
virtual dispatch and access control; generic reflection; leak detection for
borrowed pointers; full ISO C coverage. The borrow/exclusivity and data-race
models, with what is enforced today, are written down in
[spec/models](spec/models/borrow-exclusivity.md).

Raw C idioms: `strncpy` that fills the whole known destination without a NUL
is rejected, flexible-array copies exceeding the dynamically allocated tail are
rejected (unknown dynamic extent is rejected in STRICT), and signed/unsigned
comparisons are rejected when the signed operand is provably negative
(`tests/compiler/raw_extent/`). Cross-TU declaration mismatches are rejected
from interface manifests beside objects or compared across source inputs; a
legacy object with no manifest is UNKNOWN in non-STRICT and rejected in STRICT
(`tests/compiler/abi_manifest/`). General races remain unproven (static lockset
detection only). Macro double evaluation and pointer-reassignment leaks are
now reported
(the first by the backend's unsequenced-modification warning, the second by the
flow check); a stale handle that crosses a translation unit after the
allocator reused its address is still not detected. `goto`/`longjmp`
bypassing live cleanup is a STRICT error; plain jumps warn. `LangFeatures.h`
names for `move`, `borrow`, `cplus_trusted`, `cplus_no_cleanup` are planned,
not implemented. See [known gaps](../tests/known_gaps/README.md) and
[RUST_COMPARISON](RUST_COMPARISON.md).

`--legacy-c` turns every check off and is for compatibility experiments, not
safe code. Performance numbers in the [README benchmarks table](../README.md#-benchmarks-and-proof-measured-this-host)
are host-specific measurements, not portability or safety evidence; the
Blood CLI benchmark harness moved to
[awesome-c-plus](https://github.com/haseeb-heaven/awesome-c-plus/tree/develop/benchmarks/cli-ports).

## 8. Evidence index

- Compiler capabilities and sanitizer support: [CAPABILITIES](CAPABILITIES.md)
- Portability probes and platform matrix: [PR32](abi/PR32_LIBC_PORTABILITY.md)
- ASan host audit: [ASAN_AUDIT](libc/ASAN_AUDIT.md)
- libc coverage and tool limits: [COVERAGE](libc/COVERAGE.md),
  [COVERAGE_TOOL_LIMITATIONS](stdlib/COVERAGE_TOOL_LIMITATIONS.md)
- Build/test status: [STATUS](STATUS.md)
- Cross-platform runtime proof: [proof](../proof/real_apps_cross_platform/)
- CI definitions: [libc-crt](../.github/workflows/libc-crt.yml),
  [libc-portability](../.github/workflows/libc-portability.yml)
