# Changelog

## Unreleased

Merged on `develop` after `v0.5.0-alpha`. Only what has landed is recorded here; nothing pending is listed.

### Desktop UI: GTK4 backend
- **GTK4 + GtkSourceView backend proof of concept (#1068)**: `examples/gtk4_editor/` pairs a plain-C shim (`gtk4_ui.c`/`gtk4_ui.h`) with a C+ facade (`gtk4_desktop_app`, `gtk_app.hp`) and an editor app (`main.cp`) for native GTK4 windows: menu bar, toolbar, file explorer, output panel and a GtkSourceView editor with C+ highlighting via `lang-specs/cplus.lang`, plus CMake build/install, `smoke.sh` and `reports/gtk4-backend-poc.md`. Cached handles for the menu bar, toolbar, explorer slot, editor view, output view and output buffer are weak pointers, so calls after the window is destroyed return their "nothing to do" value instead of dereferencing freed widgets, and the close/quit path no longer leaves a dangling window handle.
- **Shim memory safety and threading (#1066)**: shim calls from a non-UI thread are refused instead of touching the GTK widget tree; the pump and application hooks stay safe across teardown (shared alive flag, the `GApplication` stays referenced across `gtk4_run`, the activate handler is disconnected on close, weak-pointer slots are cleared before the desktop is freed, the window handle is dropped after `gtk4_quit`); a failed screenshot write is reported and an empty `append_output` is ignored.
- **C+ strings across the facade and app (#1067)**: every string in `gtk4_desktop_app` is a `string` value from `stdlib/string.hp` (`c_str()` only at the plain-C call); `main.cp` builds its report and output messages with `string::append`, owns the path it passes back to the shim, and walks the buffer by length so embedded NUL bytes no longer end the line count early.
- **Build, install and smoke paths (#1065)**: `smoke.sh` resolves the binary, output and language directories against the caller's directory and supports an installed language directory and the `.exe` suffix; CMake prefers `pkg-config` but falls back to direct header/library lookup under `CPLUS_GTK4_ROOT`, installs the binary and language specs, guards the ctest entry on a shell, and names the missing package and its install command. Build and smoke are verified on macOS; Linux and Windows are documented only.

### Documentation
- **README UI backends (#1071)**: "UI libraries and backends C+ supports today" lists SDL3 + Nuklear, microui + SDL3, SDL3 direct, GTK4 + GtkSourceView, WebGPU, WebAssembly / browser canvas and the headless widget core with a sample and a "use when" line each, and states that there is no terminal/ANSI or raw framebuffer backend in the repository today.

### Website
- **GTK4 code editor in the showcase (#1070)**: the showcase catalog and site list the native GTK4 + GtkSourceView code editor with a screenshot, marked as also compiled to WebAssembly so it runs in the browser.

## v0.5.0-alpha

**Why the minor bump.** Adds a first-class browser WebAssembly target (`--target=wasm32-emscripten`), a wider core language surface (scoped enums, `static_assert`, `using` aliases, `decltype`, static class members, explicit/deleted constructors), a std::string-parity string API, iterator and algorithm layers, a renamed `Error` API, regex/serialization/facility headers, concurrency primitives, and length-delimited native string printing.

**What this release does not claim.** The Linux `/v1/run` OS-enforced sandbox and the browser Worker scheduling boundary are unchanged from `v0.4.0-alpha`; on macOS the API's "honest local mode" still has no filesystem or network isolation. On `wasm32-emscripten`, threads link but are rejected at runtime. Browser/WebGPU coverage depends on the toolchain and a headless browser being present; it is not a universal guarantee.

### Language
- **Range-for over header-declared classes (#996)**: the range-for rewriter consults external `.hp` class summaries and carries method arities, so `for (x : v)` works over header-declared containers (including the native stdlib vector) while template-vector and local-class paths are unchanged.
- **Core language additions (#1012)**: scoped enums (`enum class`), `static_assert`, `using` type aliases, `decltype`, static class data members, deleted and explicit constructors, class-by-value returns, and in-class `static_assert`.
- **Template fixes (#997, #1012)**: recursive function-template calls resolve to the instantiated function; the struct tag is preserved when deducing from a struct value; template-to-template calls inside instantiated bodies resolve; member templates, bool substitution, pointer/struct deduction and self pointers are supported; unsupported default template arguments are named in the diagnostic.
- **Frontend and `auto` fixes (#888, #889, #914, #915, #930, #936)**: `try`/`throw` identifier handling, `#if 0` lowering leakage and UTF-8 BOM fixed; default arguments evaluate in the declaring scope; `auto` infers array extents and class types from `.hp`-returned classes; `defer` lowers only in statement keyword position.
- **Resource and thread-borrow rules (#998)**: implicit resource copies through conditional/comma expressions are rejected; assignment lvalues are excluded from the copy scan; stack borrows passed to `thread_start`/`thrd_create` are rejected.

### Targets
- **`--target=wasm32-emscripten` is a first-class target (#1015)**: `emcc` compiles the lowered C and `em++` links the SDL3 and `emdawnwebgpu` ports against a C+ runtime built per link for the Emscripten sysroot. `--print-targets` and `--print-target-capabilities` report the target; missing or too-old Emscripten or missing ports are diagnosed before lowering.
- **C+ WebGPU header (#1015)**: `stdlib/webgpu.hp` exposes `webgpu.h` with an RAII instance facade, callback plumbing and string-view helpers.
- **Desktop graphics correctness (#1016)**: missing SDL3 headers fail with a clear diagnostic; `gfx_nuklear`/`gfx_microui` are inert when closed (no NULL dereference); the audio demo writes a valid PCM WAV header; `gui_methods` links STB.
- **SDK header namespace (#1013)**: `<cplus/...>` angle includes map onto the installed `include/cplus` tree and vendored third-party headers; Homebrew system SDK prefixes are probed so `<cplus/gfx_sdl3.hp>` and friends compile out of the box.
- **WASI filesystem capability guards (#1003)**: the filesystem API refuses operations outside preopened directories and covers the WASI capability-denial path.

### Stdlib
- **`string` and `string_view` parity (#995)**: dynamic `read_line()` grows the string buffer as input arrives and is failure-atomic; `string_view` gains `at`/`find`/`find_from`/`equals_view`; `string` adds the positional find family, failure-atomic `assign`/`append_n`/`insert`/`erase`/`replace_at`, plus `resize`, `shrink_to_fit`, `swap`, `data`, `front`, `back`, `pop_back`, `at_checked` and `substr_new`.
- **`Error` API and naming (#1007)**: the error class is renamed to `Error` with `success`, `has_error`, `code`, `category`, `message`, `clear`, `set` and `set_category`, while `ok`/`failed_now`/`what` forward and a typedef keeps the old spelling for C declarations; in-repo callers migrated to `Error`, public parameter names were de-abbreviated, and API conventions/naming-audit/migration documents were added.
* **Container API gaps (#1002)**: generated `vector<T,policy>` gains `capacity()`, `reserve(n)`, `resize(n, value)`, `emplace_back(value)` and `swap(other)`; `deque`, `list`, `forward_list` and `inplace_vector` gain `swap`, `resize` and `emplace_back`; adaptors gain `swap`; and `span<T>`/`string_view<char>` expose `data()`.
- **Iterator and algorithm layers (#996)**: `stdlib/iterator.hp` adds `iterator`, `reverse_iterator`, `const_iterator` and `const_reverse_iterator` with bounds-checked movement/comparison and end-safe `value()`/`address()`; `stdlib/algorithm.hp` adds template algorithms over trivially copyable scalar ranges (heapsort `sort`, merge `stable_sort`, `partial_sort`, heap operations, find/count/all_of/any_of/none_of, `for_each`, `equal`, `mismatch`, binary search, copy/move, transform/replace/remove, reverse/rotate/unique, min/max, accumulate/inner_product, adjacent_difference, includes and sorted set operations).
- **Concurrency and atomics (#993)**: atomics gain memory orders, fetch operations, 64-bit/pointer/flag types and validated `atomic_ptr` order combinations; a pthread-based concurrency header supplies runnable primitives; the analyzer treats `_Atomic` struct members and array elements as atomic storage.
- **Facilities (#1008)**: RFC 9562 UUID values (v4/v7), an INI-style configuration store with typed getters, a stat-polling file/directory watcher, and a memory-mapped file view.
- **Regex, validation and serialization (#1014)**: `Regex` over POSIX extended regular expressions with explicit limits and zero-length match handling, reusable validation facilities, and a versioned JSON-based serialization foundation, all using the `Error` API.
- **Container capacity and owning-vector fixes (#1056)**: owning-vector `resize()` shrinking releases stored elements in place so policy marks stay balanced (fixes a leak that could spin the shrink loop); `vector::reserve()`, `capacity()` and `push()` now agree on a single chain fill order and advertised capacity (fixes #1046, #1047).
- **Managed string fixes (#1052)**: `assign`/`insert`/`append`/`replace` handle self-referencing windows, `resize()` returns failure atomically when growth is refused, and `trim()` preserves embedded NUL bytes in its returned copy.
- **Filesystem copy safety (#1050)**: `File::copy_to` refuses copying a file onto itself through `./`, symlink or hard-link aliases, and a failed copy removes the destination only when this call created it.
- **Filesystem API (#1003, #1001)**: `File`, `Directory`, `DirectoryIterator`, `Path`, `FileMetadata`; binary-safe `string::append_bytes`; directory iteration and `path_is_symlink` / `path_permissions` / `path_set_permissions` / `path_modified_time` helpers; hardened path normalization, recursive copy/remove guards, symlink-prefix refusal and temp-root cleanup.
- **Process, environment, pipe and signal APIs (#1004)**: RAII `Signal` over `sigaction`, plus `Environment`, `Process` and `Pipe` handles with standard error records.
- **Time and deterministic randomness (#1006)**: `Duration` (unsigned 64-bit nanoseconds, saturating arithmetic), `DateTime` (Unix epoch + explicit UTC offset, `to_utc`/`to_local`, `format()`), `Stopwatch` (monotonic clock), and inline-state `xoshiro256**` `Random` seeded via SplitMix64 with unbiased bounded sampling and in-place Fisher–Yates shuffle (explicitly not cryptographic).
- **Native string formatting in `print`/`println` (#1000)**: a length-delimited `CPLUS_PRINT_SLICE` formatter kind registers `string` and `string_view` through the formatter extension hook, preserving embedded NUL bytes and never reading past the stored length; escaped `{{`/`}}` braces are supported and the rewriter prints `c_str`/`size` classes through the same path.
- **Generic utility types (#1011)**: `Optional<T>`, `Result<T,E>`, `Variant<T1,T2>`, `Pair<T1,T2>`, `Reference<T>`, `FunctionReference<R,A>` and `swap_values<T>`; the existing concrete `optional_*`/`result_*`/`variant_*` APIs stay unchanged, inactive payload fields are zeroed so an owning payload drops once, and variadic packs remain a documented lowering limit.
- **Allocation and wrapper hardening (#797, #804, #808, #469)**: `datastack<T>`, `pool<T>` and arena allocation APIs; self-contained C+ wrapper headers; 21 runtime helpers made internal; allocation-failure `realloc` paths and string-alias refusal.
- **Examples (#1009)**: user-facing examples use C+ strings, RAII file wrappers and `{}` printing instead of `const char *` helpers.

### Safety and compiler fixes
- **Bounds and liveness (wave 6)**: multidimensional and alias subscripts are checked at every declared depth, including pointer-to-row and typedef-row shapes and interior element pointers, with one-past address-of allowed on member arrays (#1058); a runtime dereference liveness guard traps reads of released or recycled managed allocations, with the compiler tracking managed pointers across table getters and `raw_data()` (#1062).
- **Concurrency analyzer**: rejects unprotected host writes racing with thread accesses, compares lock sets for inconsistent mutex protection, and diagnoses in-function lock-order inversions (#1053).
- **Type checking and class semantics**: relational comparison and subtraction over distinct pointers from the same array, call-site-scoped template argument deduction from the full expression type, array decay for `auto` initializers, and the declared underlying type of `enum class` (#1060); plain class parameters retain value semantics while `T &` and owning drop types keep borrow lowering (#1061).
- **Rewriter and extents**: full constant-expression folding for array extents, brace-initializer element counts and designated index expressions (#1054); out-of-range fixed capacity diagnostics and recursive `#if`/`#elif` constant-expression evaluation (#1055); file-scope and multi-declarator class construction, `using` alias declarators, `for (auto *p : arr)` over pointer arrays and CRLF line-spliced string extents (#1059).
- **Runtime guards**: `print()` of char-array struct members is bounded to the member extent, and explicit `%c`/`%C` width in `scanf_s` is clamped to the destination capacity (#1051).
- **Bounds and analyzer**: decayed fixed-size array members bounds-checked (#991); runtime checks for dynamic subscripts into array members (#988); VLA typedef aliases, heap step aliases and `_Generic` controlling expressions (#975); analyzer ordering, call-argument dereference and heap pointer arithmetic (#913); VLA typedef accesses (#958); bounds soundness hole and one-past false rejections closed (#893); constant folding and pointer guards (#860); Safe-mode instrumentation for bit-fields, vector elements and bit-field `auto` (#887).
- **Class and runtime correctness**: construct and destroy class-typed members (#990); `print()`/`print_fmt()` dispatch without `typeof` on bit-fields (#985); `print()`/`scan()` bounds and decimal parsing (#978); `print()` method-call lowering and `realloc` rebind bounds (#976); `try`-modified locals kept live across `longjmp` at `-O2`/`-O3` (#977); print-buffer depth and size-overflow guards (#825); TLS reclaim, scan validation and OOM unlock (#846).
- **Ownership, provenance, concurrency**: per-thread slot and host alias soundness (#974); `_Thread_local` treated per-thread in data-race checks (#960); concurrency defects and pointer-copy race (#935); provenance for struct value copies and struct fields (#892, #865); declaration-keyed release state (#864); `goto` RAII cleanup and non-throwing fnptr aliases (#866); throws from `catch` skipping owners and `longjmp` across `try` frames (#853); unverified externs with `_Atomic` pointer aggregates (#854); strict fail-closed coverage gap (#868); loop-leak CFG and realloc initializer gaps (#800); unresolved cross-TU pointer writes fail closed (#795); stricter ownership summaries (#871); dynamic escape, aliasing, leak, race and exception-helper gaps (#465); deeper helper summaries and STRICT cross-statement borrow aliasing (#475); token-level out-parameter escape check (#473); defect-campaign fixes (#822, #782, #796, #801).
- **Parsing and rewrites**: multi-word template arguments, class default arguments and chained method calls (#912); object-like macro token-paste visibility and unevaluated `sizeof` bounds (#983); variadic/token-pasting macro VIS-1 bypass and `malloc(n * sizeof *p)` rewrite (#973); attribute prototypes fail closed and local throw expressions are not rethrows (#957); `CPLUS-NONNULL` null-constant detection tightened (#872); `defer` placement (#915).
- **Driver diagnostics (#1057)**: `--diagnostics-format=json` now emits the diagnostics record on pre-lowering rejection paths (missing input, sanitizer conflict, option errors), and STL prelude insertion preserves original C+ line numbers in text and JSON diagnostics.
- **Driver fixes**: six confirmed driver defects (#933, fixes #918, #919, #920, #921, #927, #928); stale outputs removed when a build fails (#847); delimiter-nesting limit before parser-stack overflow (#911); object files linked when given as sole inputs (#894); default-argument declaration scope (#889).
- **Playground safety parity**: same-call borrow check, local-address returns and thread fail-closed behavior in the browser path (#798); frontend traps healed and embedded NUL bytes rejected (#907, #895, #896).

### Tooling
- **`c+ fmt` source formatter (#994)**: token-preserving layout formatting with `--check`, `-i` and stdin; only whitespace is rewritten (tokens emitted verbatim and in order), preprocessor directives and multi-line comments/strings are copied verbatim.
- **Make-style dependency generation (#994)**: `-MMD`, `-MD`, `-MF`, `-MT`; the driver rewrites lowered temporary paths back to the original C+ input and header paths; `-c -o <object>` defaults to `<object>.d`.
- **API and editor tooling**: OpenAPI-backed artifact metadata by default with caller-bound retrieval and opt-in inline bytes (#463); per-caller compile/execution limits and in-instance job cap (#461); WASM guest-memory cap with exhaustion reporting (#464); TextMate/VS Code and Sublime grammars with drift check (#457); tree-sitter grammar, Zed extension and Neovim plugin (#462).
- **Website/playground**: step-through code visualizer (#484); searchable showcase catalogue with 62 apps/games (#459, #468, #489, #490); browser-playable Doom and CLI port cards (#456); WASM bundle rebuilt and checked by `build.sh --check`.
- **Release plumbing**: release-assets workflow checks out the repository before attaching assets (#455); relocatable macOS SDK with bundled dylibs and provenance (#467); macOS arm64 CI pinned to `macos-15` (#458).

### Tests
- **Unified verification matrix (#999)**: `tests/verify/run_verification.py` runs 18 verification dimensions mapped in `dimensions.json` to existing suites and fixtures, with the fail-closed status vocabulary (`PASS`/`FAIL`/`UNSUPPORTED`/`NOT_TESTED`/`UNAVAILABLE`/`INFRA_ERROR`) and JSON/Markdown reports; `run_performance_smoke.py` checks the exact `bounds_sum` output and records wall time as an observation only.
- **Target and header coverage (#1015, #1016, #1013)**: `tests/wasm-emscripten` builds one probe per graphics/GUI header and runs DOM-free probes under Node; `browser-render.sh` reads back rendered canvas pixels in headless Chrome; desktop graphics gate; compile-only sweep of the public `<cplus/...>` namespace.
- **Feature coverage**: filesystem and WASI capability tests (#1003, #1001); process/environment/pipe/signal tests (#1004); time/random tests (#1006); native string formatting and embedded-NUL tests (#1000); `fmt` and `deps` suites wired into `tests/run_tests.sh` (#994); class/resource/template regressions (#1012, #1011, #997, #998).
- **Newer suites wired into `tests/run_tests.sh`**: `version_json`, `fmt`, `deps`, `cli_compat`, `clean_stderr`, `function_visibility`; regression and hardening runners (#469, #465, #460, #471, #485, #801, #867, #868).
- **Container coverage (#1002)**: tests cover the new swap/resize/capacity/reserve/emplace_back and view data() APIs.
- **Stdlib API and coverage tests (#996, #1017, #1019)**: iterator/algorithm cases cover every iterator method and algorithm against hand-computed output; filesystem/process tests were migrated to `Error` and safe thread borrows; stdlib coverage includes the new filesystem helpers and WebGPU facade.
- **Release verification**: `tests/release_verify/run.sh <extracted-sdk>` validates a shipped SDK without a source tree; `tests/release_verify/simulate-release.sh` mirrors the release workflow for one target.

### Documentation
- README, SDK/API docs, safety models, specifications and limitation pages were refreshed alongside the code.
- **Version**: the language/SDK version is now `0.5.0-alpha` (`CMakeLists.txt` `0.5.0`, `compiler/LangFeatures.h` `kLanguageVersion`, CLI `--version`, website download links, README, packaging derived from CMake).

### Verification
Measured on macOS arm64 (Apple Silicon, clang 23.1.8 from Homebrew LLVM) from `develop` at `539316cc4` plus this version-bump commit, built with `nice -n 10 cmake --build build --target c+ --parallel 2`:

- `./build/c+ --version` → `C+ 0.5.0-alpha`, exit 0; `--version --format=json` reports `cplus.version/1` with `compiler_version`/`language_version` `0.5.0-alpha`.
- `CPLUS_BIN="$PWD/build/c+" sh tests/run_tests.sh` → **558 passed, 0 failed, 0 documented gaps**.
- `CPLUS_BIN="$PWD/build/c+" sh tests/core/run.sh` → **163 passed, 0 failed**.
- `CPLUS_BIN="$PWD/build/c+" sh tests/cli/diagnostics_json_test.sh` → **PASS**.
- `CPLUS_BIN="$PWD/build/c+" bash tests/compiler/abi_gate/run.sh` → **PASS (13 suites)**.
- `sh tests/crt/unit/run_unit_tests.sh` → **107 passed, 0 failed**.
- `sh tests/libc/run_libc_tests.sh` → **118 passed, 0 failed**.
- Website suite: `node website/tests/playground.test.mjs` (17 passed), `catalog.test.mjs`, `visualizer.test.mjs`, `compiler-wasm.test.mjs`, `compiler-wasm-sandbox.test.mjs` all exit 0; `./website/playground/cplus-wasm/build.sh --check` → `bundle is current`.
- macOS relocatable package: `cmake --install build --prefix stage`, copy `libcplus_hardened.a`/`libcplus_safecrt.a`, `sh packaging/package-macos.sh stage dist macos-arm64 v0.5.0-alpha` → `dist/cplus-v0.5.0-alpha-macos-arm64.tar.gz` (87M, 524 members) and `.zip` (88M); relocated `bin/c+ --version` runs and every @rpath entry ships in `lib/`.
- `sh tests/release_verify/run.sh /tmp/cplus-rel` on the extracted tarball → **RELEASE_VERIFY 15 15 0**.
- `sh scripts/release_gate.sh dist v0.5.0-alpha` on this machine exits 3 as expected: the local asset set is macOS arm64 only, and the Linux tarballs, `.deb` and `.pkg.tar.zst` are produced by the release workflow on their runners. The tag workflow must see exit 0 before publishing.

## v0.4.0-alpha

**Why the minor bump.** `0.4.0-alpha` (not `0.3.4-alpha`) marks two interface-level additions since `v0.3.3-alpha`: a new first-class compilation target (`--target=wasm32-wasi`, with its own toolchain discovery, capability report and conformance suite) and a driver whose command line follows gcc conventions (flags and inputs in any order, `-c`, `-o`, `-fsyntax-only`, plus `c+ verify`).

**What this release does not claim.** On Linux, `/v1/run` executes submitted programs inside an OS-enforced sandbox (user, mount and network namespaces, seccomp filter, rlimits, PID-1 reaper) and reports what actually ran in `execution.sandbox`; where those facilities are unavailable — notably macOS, the "honest local mode" — there is **no filesystem or network isolation**, and the response says so instead of claiming a sandbox. The browser playground now runs its compile and run pipeline in a Worker with a watchdog and `cancel()`, so a runaway program is terminated instead of freezing the tab; that is a scheduling boundary, not a syscall or filesystem sandbox. The `wasm32-wasi` target keeps C+ lowering, AST/ownership analysis and `--strict` ahead of target lowering, but sanitizers, threads, `--auto-runtime` and `c+ run` are rejected for it.

### New target: wasm32-wasi (#438, #442)
- **`--target=wasm32-wasi` is a first-class target**: native (default, or the host triple) and `wasm32-wasi` resolve to a target kind; any other name is rejected with a listed-targets diagnostic instead of being forwarded to the backend. `--print-targets` and `--print-target-capabilities` report the selectable targets and the per-target feature matrix in text or `--format=json`.
- **Pinned WASI toolchain**: the sysroot and runtime/shim objects come from the same content-addressed `sysroot.tar` assets the browser pipeline uses; the driver compiles the lowered C with `--target=wasm32-wasi` against them and links the C+ runtime, `mmap` and safe-libs shims. `CPLUS_WASM_DIR`/`CPLUS_WASI_SYSROOT` override the location outside `--strict`. The assets are installed into `share/cplus/wasm`.
- **C+ safety parity before lowering**: the ownership/AST analysis and STRICT mode run on the C+ source; sanitizers, `--auto-runtime` and `c+ run` are rejected for this target with explicit diagnostics.
- **Conformance corpus**: `tests/wasm/run.sh` runs a shared native/WASI corpus (exit/stdout, RAII/defer, exceptions, CTL strings, runtime services, bounds and checked-arithmetic traps, negative null/bounds/thread/clock cases) through the WASI preview1 runner.
- **32-bit-clean stdlib hashing**: the metadata/view/allocation hash helpers mix in `uint64_t` unconditionally, so `wasm32` no longer trips `-Werror=shift-count-overflow`.

### Driver and CLI
- **gcc-style driver (#394)**: options and inputs may appear in any order; `-c`, `-o`, `-fsyntax-only` and `--help` follow gcc conventions, and the examples/tests were updated to invoke it that way.
- **Machine-readable version (#342, #358)**: `c+ --version --format=json` (also `--format json`, `--json`) emits the `cplus.version/1` single-line schema; human output is unchanged byte for byte; an unknown format exits 1 instead of falling back.
- **`c+ verify` orchestrator (#285, #371)**: discovers ESBMC and Frama-C, lowers once with `c+ build -c --emit-c`, runs the requested backends and reports one status per backend (`BOUNDED_PASS` is never a proof; a run with no installed backend exits 3 UNAVAILABLE).
- **ESBMC backend (#285, #353)**: a runtime model for the lowered C+ abort conditions plus a nine-expectation corpus, including a deliberately unsound case and an `UNSUPPORTED` row that records what the model cannot represent.
- **Frama-C Eva backend (#383)**: adapter, corpus manifest and Linux CI job; alarm lines count as FAIL even when the summary reports zero.

### Runtime and code generation
- **Inlined safety guards and lower managed-allocator overhead (#450)**: runtime fast paths for the bounds/non-null/checked-arithmetic guards are inlined and slow paths hinted; dynamic-size allocations are registered and managed-allocator bookkeeping is cut; roots created inside merged provenance snapshots are kept; the playground bundle was rebuilt for the new paths.

### Safety analysis and ownership
- **Fixed unsoundness (#441, #443)**: a frame-local address stored in a constant-index slot of a frame-local array and then copied out through an out-parameter (`slot[0] = &local; *out = slot[0];`) was accepted in DEFAULT and STRICT; it is now rejected as an out-parameter escape.
- **Ownership round 2 and residuals (#407, #420, #432, #436)**: out-parameter escapes are tracked through aliases, casts, integer round-trips, member/array stores, struct copies and decayed local arrays; a raw `realloc` retires the source pointer (use of the pre-realloc handle is rejected except on the proven-null failure path); STRICT fails closed on release of an unknown-provenance pointer and on release through local function pointers and same-TU helpers; conditional leaks at partial exits are reported; a local struct with a dangling field escaping via an out-parameter is rejected.
- **Destruction state and exception safety (#380, #388)**: repeated explicit destruction is diagnosed per path; destroyed state is tracked across reinit, move, borrow and throw; transitive throwing helpers and `goto` into an owner scope are caught.
- **Ownership transfer and leak flow (#453)**: storing an owned pointer into a struct field or an out-parameter transfers ownership and clears the local flow fact; the mempool slab is released on the alignment-overflow return path, with a `leak_field_transfer_ok` regression case.
- **Smaller semantic fixes**: VLA lifetime escapes rejected, cast provenance preserved and VLA `sizeof` fixed (#400); release of a named interior pointer rejected (#345); interior pointers inherit their owner's release state (#333); a live allocation overwritten by reassignment is reported (#362); use-after-move of `cplus_move` is diagnosed (#360); a sibling unit's free effect reaches the call site (#361); static bounds no longer hang on an unterminated function body (#346); managed string keys in CTL `map`/`set` are content-compared (#330); `cplus_set_auto_runtime` is defined so `--auto-runtime` links (#328); warnings-as-errors policy is exposed in `CompileOptions` (#329); a non-Exception catch type is rejected and a braced block deferred once (#337, #339, #355); a bare class declaration runs field initializers (#336, #356); UNKNOWN provenance notes are suppressed for library headers and null casts (#404); a reused `FILE*` address clears the stale closed-stream marker (#398).

### Verification and fuzzing
- **Fail-closed safety qualification (#441, #443)**: `tests/safety_qualification` adds a gate runner with distinct PASS/FAIL/UNSUPPORTED/NOT_TESTED/UNAVAILABLE/INFRA_ERROR statuses, a machine-readable coverage matrix, a change-impact path-to-gate policy, a CI anti-weakening audit, a negative-fixture audit and injected-defect checks. New workflows: `safety-gates.yml` (PR/push gates plus injected defects) and `safety-campaign.yml` (scheduled deterministic fuzzing).
- **Bounded frontend fuzzing (#292, #346, #409, #422)**: an in-process frontend fuzz target drives lexer, lowering and bounds passes on invariants rather than only crashes, with a retained corpus replayed in CI; semantic passes were added to the fuzzer.
- **Verification and fuzzing coverage (#383, #409, #430, #434)**: templates, optimizer equivalence, cross-TU function pointers, concurrency and Frama-C Eva model coverage.
- **Safety analysis gaps (#390)**: cross-TU ownership/ABI, provenance, races, checked arithmetic and raw-C extents closed or classified.

### Compiler API and playground
- **OS-enforced Linux sandbox (#408, #415, #429)**: submitted programs run with user/mount/network namespaces, a seccomp allowlist, rlimits, an empty `/proc` mount and a PID-1 reaper that counts threads and propagates program signals; round 2 hardened seccomp and added a ready handshake, allowlist, cgroup hooks, adversarial escape fixtures and a threat model.
- **API hardening (#435)**: the closed request schema is enforced on both API surfaces with 429 rate headers; the native server parses `Host` safely, requires an exact JSON media type, delivers 413 for chunked bodies and applies the documented 4 MiB compile file ceiling.
- **Hosted `/v1` API limits (#291, #331, #332, #366)**: Vercel functions serving the compiler API, bounded wasm execution (argv and shared output byte budget with explicit truncation flags), CPU/memory/process-count/output limits on submitted programs, per-caller rate limits, daily quota, body cap and retention.
- **Safety metadata matches what ran (#402)**: diagnostics and provenance metadata report what the pipeline actually executed; adversarial API suites cover the hosted and native surfaces (#373, #389).
- **Playground worker isolation (#350)**: compile and run run in a Worker (browser module worker / Node `worker_threads`) behind a watchdog with `cancel()`, so a runaway program is terminated instead of freezing the page.
- **Bundle staleness gate (#357)**: the website CI job now triggers on compiler and SDK changes, so the published WASM bundle cannot drift silently.

### Packaging and release
- **Resilient publish gate and qualification (#295, #359)**: `scripts/release_gate.sh` decides what may publish, refuses a set without the core Linux packages (exit 3), names a missing target and its job conclusion instead of fabricating an asset, and writes the notes with sizes and SHA-256 sums; `docs/RELEASE_QUALIFICATION.md` states the gates before a tag and what each target may claim; `package-macos.sh` writes a relocatable tarball that fails closed if a builder-local path survives.
- **All six targets qualified (#431)**: macOS uses the runner's preinstalled Homebrew LLVM where it ships CMake configs; Windows x86_64 uses the official clang+llvm 20.1.8 archive (resumable download, cached) and both Windows images provision the DIA SDK import library the exported LLVM targets name; Windows targets build, smoke-test and publish an SDK `.zip` carrying `bin/c+.exe`.
- **SDK metadata and layout (#294, #335, #341, #367)**: pkg-config and CMake package metadata, a CMake consumer example and `docs/INTEGRATING.md`; SDK data trees install under `share/cplus`; the driver resolves its tree relative to `bin/c+`.
- **Version**: the language/SDK version is now `0.4.0-alpha` (`CMakeLists.txt` `0.4.0`, `compiler/LangFeatures.h` `kLanguageVersion`).

### Documentation
- **Normative specification (#293, #347)**: the C+ 0.3.3 language specification and a feature-conformance suite.
- **Safety models and gap audits**: the borrow and exclusivity model (#363), the data-race and lock-discipline model (#364), the re-audited gap list (#365), the nullability/ownership and backend-parity investigation (#392), SDK integration guide (#294), and the four-pillar README evidence table (#444).

## v0.3.3-alpha

**What this release does not claim.** `/v1/run` has **no filesystem or network isolation**: a submitted program runs with the server user's own filesystem and network access, bounded only by the deadline, CPU-time, file-size and output budgets that every response states in `execution.sandbox`. The browser API (`window.CPlusCompiler`, which backs the playground) runs on the page's **main thread** — there is no Worker — so a runaway program blocks the tab. Neither surface is a sandbox, and this release does not claim one.

### Destructor and cleanup correctness
- **An explicit destructor no longer double-drops (#288, #301, #304)**: `drop()` used to leave the binding's automatic cleanup in place, so the scope-exit destructor ran again on an already-destroyed value. A destroy that provably dominates every later exit — a whole statement of the block, with no `if`/`else`/loop/`switch` body or `case` region between the binding and the call, and no loop owning the binding from outside its body — now discharges the obligation, so exactly one destructor call is emitted. A destroy reached on only some paths keeps the automatic cleanup but makes it observe a block-scoped drop-state flag the explicit call sets (`if (!__cplus_dropped_N) drop(&x);` at every exit); the flag is a plain `unsigned char` in the binding's own block, so no C layout changes.
- **A later use re-arms the obligation (#304)**: a dropped C+ class value is a documented valid empty object, so `d = string(...); d.drop(); d.append("fresh"); d.drop();` must still clean up — and it does. A use of a discharged binding re-arms it: the next explicit destroy is treated as a first destroy again and the exit cleanup is emitted. A method call or `&binding` re-arms instead of warning; only direct field access on a still-discharged binding is reported as use-after-destroy. Recognition is anchored to the binding's declared destructor symbol, so an unrelated `*_drop` helper taking `&owner` cannot discharge cleanup.
- **Repeated explicit destruction**: a repeat with no intervening use is inert in DEFAULT mode (nothing can have been re-allocated) and remains an error under `--strict`, which keeps exactly-once cleanup.

### CTL string input
- **`scan()` and `getline()` read straight into managed strings (#287)**: both now accept `string<arena|stack|data_stack|scope|pool>` with no intermediate C buffer. `cplus_scan_one` no longer type-checks an untaken `(uintptr_t)(x)` cast — the destination is always addressed as an lvalue and a `char *` value is copied out with `memcpy`, so no branch casts a struct to an integer. A `CPLUS_SCAN_KIND`/`CPLUS_SCAN_MANAGED` hook routes non-scalar destinations to the reader in `stdlib/ctl/string.hp`, which appends through the policy allocator; growth is checked per character, so a refused allocation is a deterministic resource error rather than a truncation, and a foreign struct destination is a type-confusion error. `getline()` drops the trailing newline, and an empty line or end of input yields `""`.
- **POSIX `getline` is preserved (#287)**: the macro dispatches on arity, so the three-argument `getline(char **, size_t *, FILE *)` declared in `<stdio.h>` still resolves to the C library function. A C+ macro may extend a C library name, never break its existing signature. Unsupported destination types are compile-time errors.

### Templates and lowering
- **Class and struct templates (#298)**: `template <typename T> class|struct Name { ... };` is now accepted and monomorphises over type parameters. On the first use of `Name<args>` per distinct argument list the body is emitted once with the parameters substituted and named `Name__cpt_<arg>`, and the use is rewritten to that name. The emitted declaration is an ordinary `class`, so the existing class lowering turns it into a plain C struct plus free member functions: fields keep their declared layout, constructors become `Name_ctor`, methods take a `self` pointer, and `drop()` keeps the RAII obligation. A policy-container field becomes one container per element type, `Box<Box<int>>` nests (the inner struct is defined first), and instantiations are placed after the types they name. A templated `struct` lowers the same way, because its body may carry member functions.
- **Named diagnostics for the forms that are not instantiated (#298)**: explicit and partial specialisation, variadic parameters, non-type parameters, template template parameters, alias templates and inheritance each report themselves instead of one blanket "class/struct templates are not supported".
- **Method bodies still require `this->` (#298, #323)**: a bare field name inside a method body is not lowered for class templates, matching the existing rule for plain classes. Whether bare field names should be allowed is open as #323.
- **A method receiver's field type is resolved in its own class (#298)**: `this->field.method()` used a table keyed by field name across the whole file, so two classes that reuse a field name with different types shared whichever declaration was recorded last and called each other's lowered methods. The current class's own declaration now wins. Plain classes hit this bug too, not only templates.
- **Function templates over policy-container parameters (#307, #308)**: a template whose parameter is `vector<T, policy> &` is now instantiated once per distinct element type instead of surviving into the lowered C as a call to an undeclared function. Policy-container declarations are recorded as full types and the template parameter list is split on top-level commas only, so `vector<T, data_stack> &vec` is no longer degraded into two fragments. Instantiated definitions are placed at the start of the top-level declaration holding the first call, after the element types they name.
- **`v[i] = v.at(j)` and `T &x` lowering (#307)**: an indexed container assignment stored its right-hand side verbatim (emitting `v . at ( j )`), and a borrowed parameter spelled `T &x` emitted `T &*x`. Both were plain-lowering bugs that reproduced without any template.

### Compiler API
- **Versioned service contract (#291)**: `/v1/version`, `/v1/health`, `/v1/check`, `/v1/compile`, `/v1/run` and `/v1/artifacts/{id}` are defined by an OpenAPI 3.1 document with JSON schemas and RFC 9457 problems, served by a zero-dependency Node service. Requests are a closed typed allowlist — no raw flags, no paths. `c+` runs once per request in its own process group with a wall-clock kill, an output cap, a scrubbed environment and a 0700 per-request workspace; a disconnect cancels the work.
- **`/v1/run` executes in a bounded child process (#291)**: the compiled binary is copied into a fresh 0700 workspace and run with a request deadline (SIGTERM, then SIGKILL), `RLIMIT_CPU`, `RLIMIT_FSIZE`, core dumps disabled and one combined stdout+stderr budget. Reported honestly as **not** enforced: memory, process count, filesystem isolation and network isolation — each response states this in `execution.sandbox` and `/v1/version` lists it under `unenforced_limits`. Execution is a deployment policy: on for a loopback development bind, off when API keys are configured, and refused at startup on a non-loopback bind unless `CPLUS_API_EXECUTION` says otherwise.
- **Outcome vocabulary (#291)**: `PASS`, `FAIL`, `UNSUPPORTED`, `UNKNOWN` and infrastructure errors stay distinct, and a verdict is never read off an exit code; execution reports its own status (`EXITED`, `SIGNALED`, `TIMEOUT`, `RESOURCE_EXCEEDED`, `NOT_RUN`).
- **`--diagnostics-format=json` (#291)**: the CLI emits machine-readable diagnostics, with human output moved to stderr in that mode.
- **Service test suite (#291)**: 148 tests — 147 pass, one documented `UNSUPPORTED` skip — at 100% line and 98.81% branch coverage of `services/api/src`, including captured-response checks against the contract.

### Browser playground
- **The WASM bundle is rebuilt from current sources and reproducible (#290)**: `website/playground/cplus-wasm/build.sh` rebuilds the lowering frontend and the embedded SDK header tables, and `bundle-manifest.mjs` records the toolchain versions with a SHA-256 for every source and artefact. `build.sh --check` re-hashes the tree, so a bundle that has drifted from `compiler/` is detected instead of invisible.
- **A stale bundle now fails CI (#290)**: the website workflow runs `build.sh --check`, so a lowering change merged without a rebuilt bundle no longer leaves the published playground on older behaviour.
- **Bundle rebuilt for this release (#290, #288, #287, #298, #300, #307)**: the committed bundle was regenerated from the release sources with `build.sh` (emcc 7.0.5, clang 24), so the playground now carries class and struct templates, the `v[i] = v.at(j)` and `T &x` lowering fixes, managed string input, template instantiation over policy containers, CTL wrapper ordering and the destructor cleanup change. The staleness gate had flagged `CPlusRewriter.cpp` and `StlTemplateLowering.cpp` as changed since the previous build — the bundle was last rebuilt for #311, and #321 touched both files without regenerating it. Only those two source hashes and the two artefacts moved; `cplus-sdk.js` is byte-identical because no header changed. Verified in the bundle itself: a `Box<int>` template compiles, lowers to `Box__cpt_int_get`, and prints `42`.
- **The site follows `develop` (#290)**: the Pages workflow deploys from `develop` as well, and the live playground serves `cplus-frontend.v3.wasm`.
- **Pinned, not rebuilt**: Clang/LLD for wasm, the wasi sysroot and the three runtime `.wasmobj` objects are not built from this repository; they stay pinned and hash-verified.

### Documentation
- **`docs/API.md`** — the practical guide to `/v1`: every endpoint in one table, the compile options and their documented rejections, the outcome vocabulary, how to start the service, and copy-pasteable `curl` commands including the error paths.
- **`docs/WEBASSEMBLY.md`** — the browser compiler pipeline, which artefacts are rebuilt versus pinned, how to rebuild, the deploy and test workflows, and the limits of the browser target. It states plainly that the playground runs on the page main thread (there is no Worker), so the missing timeout and UI blocking are documented as behaviour rather than a guarantee.
- **`docs/BROWSER-API.md`** — `window.CPlusCompiler`, the API that runs on the site, with its options, result fields and honest limits.
- **`docs/engineering/CODE_QUALITY.md`** and the vendored MIT rule sets under `docs/engineering/rules/` — repository-specific guidance distilled from the Matt Pocock agent rule books (v0.5, mini sets), linked from `AGENTS.md` and `CONTRIBUTING.md`.
- **Version**: the language/SDK version is now `0.3.3-alpha`.

### Verification
Measured on macOS arm64 from `develop` at `bbbf38ef`, built with `cmake --build build --target c+ --parallel 2`:

- `./build/c+ --version` → `C+ 0.3.3-alpha`, exit 0.
- `sh tests/run_tests.sh` → **296 passed, 0 failed, 0 documented gaps** (286 before the class-template cases).
- `sh tests/core/run.sh` → **163 passed, 0 failed**, including `explicit_drop_once` and `double_explicit_drop`.

The cases that pin each fix: `tests/core` explicit-drop cases and `tests/stdlib/deep_string_append` for `#288`; `tests/cases/class_stl_field.cp` for `#300`; the managed `scan`/`getline` cases for `#287`; `tests/cases/class_template_*` and `tests/compile_fail/class_template_*` for `#298`; the policy-container template cases for `#307`; `services/api/test/` for `#291`; `website/tests/` for the browser bundle.

## v0.3.2-alpha

### Class surface, constructors and example fixes
- **Access specifiers**: `public:`, `private:` and `protected:` are accepted in `class` bodies and ignored when lowering (C+ classes remain plain C structs).
- **Out-of-line member definitions**: `ret Class::method(...) { ... }` and `Class::Class(...) { ... }` now lower to the same free functions as inline members.
- **Constructor overloading by arity**: default and parameterized constructors can coexist; `T()` calls the zero-argument constructor, `T(args)` the matching one. `T() = default;` is supported, and `T()` on a class without a constructor is the zero-initialised value.
- **Raylib examples**: fixed stale `../raylib/include/raylib.h` includes so the 2D and 3D demos build against the system/vendored raylib.
- **Bounds instrumentation**: initializer-list subscripts such as `{x, a[i]}` are no longer mistaken for array declarations, and `int ok = p[16]` is no longer treated as declaring `p` with extent 16.
- **Version**: the language/SDK version is now `0.3.2-alpha`.

## v1.0.0-alpha.1

### Experimental alpha milestone
This is an experimental compiler/SDK milestone, not a production release and not a complete memory-safety guarantee.

- **Release readiness boundary**: Linux x86-64, Linux arm64, macOS arm64, and macOS x86-64 packaging/compiler CI cover the supported build/runtime claims in `docs/LIMITATIONS.md`; Windows remains compile-only/NOT_TESTED for general runtime use.
- **Safety-mode honesty**: Safe mode is the default with warnings-as-errors by default; `--strict` is the fail-closed mode for unverified operations; `--legacy-c` remains explicitly unsafe compatibility mode.
- **Safety analyzer hardening since 0.3.1-alpha**: checked `_s` allocator lifetime/bounds tracking; global-store lifetime-escape analysis; pointer-arithmetic bounds instrumentation; mutable-alias detection through pointer arguments; recognition of cast-null guards; and stable double-free/UAF behavior across the checked APIs.
- **Portability and integration gates**: libc-CRT integration, ABI preservation, memory-model equivalent coverage, allocator metadata synchronization, ASan/UBSan/TSan targeted checks, and Linux/macOS CI are the release evidence for this alpha. Windows runtime remains unverified.

## v0.3.1-alpha

### STL/CTL Stabilization, Nested Owning Containers & Memory Safety Audit
- **Pool free-list recycling (`#258`)**: Fixed `CPLUS_CTL_LIST_DEFINE` / `mempool` free-list recycling, allocation-failure rollback, and ASan/UBSan validation across every allocator policy.
- **Signed integer hashing & equality (`#259`)**: Accepted signed integer key spellings in `unordered_map` and `unordered_set` lowering.
- **Nested owning STL containers (`#260`)**: Added policy-propagating `_rt_clone_in` / `_rt_clone` helpers in `stdlib/ctl/vector.hp` and deep-clone / deep-release lowering for `vector<string<...>>`, `vector<vector<T, ...>>`, and `map`/`unordered_map<K, vector<V, ...>>` (with `entry_free` callbacks in hashed maps and allocation-failure rollback).
- **Allocator policy propagation (`#261`)**: Propagated container allocator policies consistently across nested CTL instantiations and OOM paths.
- **End-to-end verification & audit**: Verified on `alpha-version` with OpenQodex + `pr-review`, 2-agent major-bug hunt (`ZERO MAJOR BUGS FOUND`), `CPLUS_MEMORY_AUDIT 6/6`, `CPLUS_STL_MATRIX 48/48`, `CPLUS_STL_TEMPLATES 12/12`, `CPLUS_STL_OLDNEW 15/15`, `CPLUS_STL_POLICIES 6/6`, `CPLUS_STL_VIEWS 16/16`, `CPLUS_ADVANCED_ALL 11/11`, `issue252_interop 39/39`, `cp_breaker 24/24`, `APPS 3/3`, `CPLUS_SAMPLES 40/40`, and `ctest cplus_tests`.

## v0.3.0-alpha

### Language, Compiler & Zero-False-Positive Stabilization
- **Multi-pointer typedef declarator fix**: Fixed `isDeclaratorStarRun()` / `isKnownDeclType()` in `compiler/Sema/CPlusRewriter.cpp` so typedef double/multi-pointer declarators (`Entry **buckets = calloc(...)`) and typedef comma-separated arrays are never wrapped in `CPLUS_NONNULL(...)` or false-flagged.
- **Strict zero-false-positive fixes**: Fixed `AstSafetyCheck.cpp` and `NonNullCheck.cpp` for `argv[static N]` extents, system macro spelling (`SIG_IGN`/`SIG_DFL`), 2D array row `memmove` extents, RAII mutex guard factory/drop paths, flow-sensitive field rebinding (`field_rebind_after_free.c`), and `*quit = 0` dereference-assignment false positives.
- **Rewriter & lexer fixes**: Fixed `u8"..."` multi-char literal handling in `CPlusLexer.cpp`, `this->method()` pointer lowering and forward declarations inside `class` emission in `CPlusRewriter.cpp`, and compound-literal comma argument scanning in `declaratorBase()`.
- **Borrow-after-drop enforcement**: Added `owner->explicitlyDropped` check in `RaiiLowering.cpp` so borrows taken after explicit `drop` fail deterministically at compile time.

### Compatibility & Memory Model (7 Pillars)
1. **C source & C ABI preserved**: `--strict` and `--legacy-c` preserve C source semantics and standard C `sizeof`/`alignof`/struct/union/raw `T*` layouts (`tests/abi/run_abi_layouts.sh`: `70/70`; `tests/compiler/abi_gate/run.sh`: `PASS (12 suites)`).
2. **C++ syntax source preserved (C++ ABI unconstrained in modern layer)**: Supports `class`, constructors, `this->`, and C++-syntax CTL containers (`std::vector<T, arena>`, `std::map<K, V, arena>`, `std::set`, `std::string`).
3. **Zero-heap modern CTL / Goose datastacks**: Arena (`stdlib/arena.hp`), thread datastack (`stdlib/datastack.hp`), fixed pool (`stdlib/mempool.hp`), scoped scratch rewind (`stdlib/scoped_mem.hp`), and compile-time heap blocker (`stdlib/no_heap.hp` / `-DCPLUS_NO_HEAP`). Verified by `tests/cplus_stl/run_all.sh` (`214/214`, including `no_heap` `55/55`) and `tests/memory_model/run.sh` (`MEMORY_MODEL_TEST 3 3 0`).
4. **Modern C+ stdlibs are optional**: Standard ISO C headers (`<stdio.h>`, `<stdlib.h>`, etc.) work unmodified; users can opt into checked Safe-C `_s` (`stdlib/safe/` `malloc_s`, `calloc_s`, `realloc_s`, `free_s`, `strcpy_s`, `memcpy_s`, `fopen_s`, ...) or zero-heap CTL.
5. **Full SDK packaging**: `CMakeLists.txt` install rules, `.github/workflows/release.yml`, and `.github/workflows/release-assets.yml` package both `bin/c+` and full C+ SDK source (`include/`, `stdlib/`, `third_party/ctl/`, `lib/*.a`, `share/cplus/libc_contracts.json`, `SDK_README.md`), with automatic standalone header/lib discovery in `compiler/Driver/Driver.cpp`.
6. **Distribution packages**: `packaging/package-debian.sh` (`.deb`), `packaging/package-arch.sh` (`.pkg.tar.zst` + `PKGBUILD`) and `packaging/package-windows.sh` (`.zip`) build Debian, Arch and Windows artifacts from the same installed stage, so the release page carries the compiler, the SDK sources and native packages for every verified target.

### Release-candidate hardening (post-PR review)

- **`--strict` print dispatch false positive**: `cplus_print_arg`, `CPLUS_FMT_KIND` and `CPLUS_SCAN_KIND` dispatched with `_Generic((x) + 0, ...)`. The `+ 0` is runtime arithmetic inside a macro expansion, so STRICT refused to certify any `print`/`println`/`scan` call with a variable operand. The integer types are now enumerated in `_Generic` directly and STRICT accepts them.
- **`cplus_println_end()` on an empty buffer**: one bare `println()` with no values wrote `buf[0] = '\n'` through a never-allocated per-thread buffer and crashed. The empty-line case now grows the buffer through the checked append path.
- **`_Bool` printing**: `_Bool` operands previously promoted to `int` and rendered as `1`/`0`; they now reach `CPLUS_PRINT_BOOL` and render `true`/`false`, matching the runtime contract and the other suites. Golden updated in `tests/cases/cp_headers.expected`.
- **Stale print expectations**: `tests/runtime/test_runtime_safety.c`, `tests/edge100/runtime/harness.cp`, `benchmarks/scoped_bump`, `benchmarks/scoped_apps` and `benchmarks/safety_compare` still assumed the pre-split `print` (newline-terminated). They now use `println` where a line is expected, and the raw-entry-point cases pair `cplus_print_begin()` with the matching terminator.
- **`realloc` source contract**: `tests/edge100/runtime/harness.cp` released the retired source pointer after `cplus_realloc`. `realloc` retires it (documented in `docs/CORE_SAFETY.md`), so the cases now release only the result.
- **Over-long `scan` case**: `scan_str_bounded` is a fail-closed case (6-byte token into a 4-byte destination, exit 101); the expectation row claimed success.
- **Benchmark flake**: the scoped-bump `ratio_ge_2` claim now measures best-of-3 per arm, so the deterministic 2x claim is not decided by one noisy scheduler sample.
- **E2E harness paths**: `tools/run_all_os_e2e.sh` now resolves `build/c+` (the documented layout) with `build-alpha/c+` as fallback, and runs CTest from the build tree that exists.

### Real GPU Games, Examples & Migrated Suites
- **Real GPU 3D games & GUI apps**: Upgraded and verified `doom3d.cp` (`DOOM3D 10 10 0`), `doom_pico` E1M1 (`DOOM_PICO_CPLUS 12 12 0`), `minecraft3d` (`MINECRAFT3D 12 12 0`), `craft_cplus` (`CRAFT_CPLUS 10 10 0`), `raylib_demos` (`RAYLIB_DEMOS 12 12 0`), `Nuklear` (`NUKLEAR_GUI_TEST 7 7 0`), `microui` (`MICROUI_TEST 6 6 0`), and `ports_modern_c` (`32 32 0`).
- **Examples & stdlib migration**: Migrated `deep_*.cp` (`87/87`) and `examples/cplus_samples/` (`40/40`) and all `tests/cplus_syntax/run*.sh` suites (`100%`). Fixed `benchmarks/run_complex_bench.py` 6-phase parser and test runner `build/c+` fallback paths.

### Verification & Benchmarks (macOS arm64)
- Compiler tests: `202 passed, 0 failed`; Core safety: `163 passed, 0 failed`; Libc: `118 passed, 0 failed`; CRT unit: `106 passed, 0 failed`; Deep stdlib: `87 passed, 0 failed`; CTL suite: `214 passed, 0 failed`; Complex 6-phase checksum benchmark (`scale=5`, `runs=3`): all 6 checksums identical across `c+ safe`, `c+ legacy`, and `clang -O2`.
