<!-- C+ project README -->
<h1 align="center">C+</h1>

<p align="center">
  <img src="https://d2ol7oe51mr4n9.cloudfront.net/user_3JErG8zqlGYsweMFsNFFIyLXBPW/d8b86101-36f0-420a-b06f-9f6427f3c909.png" alt="C+ — The safest next version C++ never shipped" width="680">
</p>

<p align="center">
  <strong>The safest next version C++ never shipped.</strong><br>
  An experimental C-compatible language focused on compiler-assisted safety, deterministic cleanup, and native performance.
</p>

<p align="center">
  <a href="https://github.com/haseeb-heaven/c-plus/stargazers"><img src="https://img.shields.io/github/stars/haseeb-heaven/c-plus?style=for-the-badge&logo=github&color=gold" alt="GitHub stars"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue?style=for-the-badge" alt="MIT license"></a>
  <img src="https://img.shields.io/badge/language-C%2B%2B20-00599C?style=for-the-badge&logo=cplusplus&logoColor=white" alt="C++20">
  <img src="https://img.shields.io/badge/status-experimental-orange?style=for-the-badge" alt="Experimental">
</p>

---

## ✨ What is C+?

C+ is a new programming language designed by Heaven — a C extension language in the family of C3, Odin, and Zig, built around stronger compile-time and runtime safety.

## 🌐 Try it Online

- **Playground:** [C+ Playground](https://haseeb-heaven.github.io/c-plus/playground/)
- **Website:** [C+ Website](https://haseeb-heaven.github.io/c-plus/)
- **Showcase** [C+ Apps/Games](https://github.com/haseeb-heaven/awesome-c-plus) </br></br>
In plain terms: if you know C, you already know how most C+ code reads. You write `.cp` source files with familiar C syntax, pointers, structs, and direct control over memory layout, and the `c+` compiler builds native executables that keep the C ABI and link existing C libraries unchanged. On top of C, C+ adds compiler-assisted bounds/lifetime checks, runtime guards, deterministic RAII cleanup (`class` + `drop()`), checked Safe-C (`*_s`) APIs, and an optional zero-heap CTL/STL standard library backed by arenas, pools, and datastacks.

## 🧱 The four pillars — what C+ delivers today, and where each stops

| Pillar | Delivered today | Where it stops | Details |
| --- | --- | --- | --- |
| 🔒 **Memory safety** | Lifetime, bounds, nullability and lock checks; runtime bounds/double-free guards; `--strict` fails closed. | Not general safety: no borrow checker or typed lifetimes, no generation tags, memory escapes accepted, global-pointer races unseen, WASM skips ownership analysis. | [Limitations §7](docs/LIMITATIONS.md#7-language-and-safety-limits-condensed) |
| ⚡ **Performance** | Native Clang/LLVM code: parity on the 8B loop, 1.01–1.05x C on three suites. | Guards cost 2.4–10.7x on guarded workloads; opt-outs unsafe; host-specific numbers. | [Benchmarks](#-benchmarks-and-proof-measured-this-host) |
| 🚀 **Fast compilation** | One pass + one clang call: 0.304 s vs C 0.049 s, C++ 0.154 s, Rust 0.117 s. | About 6x clang for plain C; no incremental build or object cache. | [Cross-language table](#cross-language-benchmark--one-row-per-language-macos-arm64-checksum-verified) |
| ✍️ **Easy syntax** | C syntax plus `class`/RAII `drop()`, generic containers, CTL `scan`/`getline`, `defer`. | Needs `this->field`; `setjmp`/`longjmp` exceptions skip destructors; policy tags must match allocation site. | [Examples](#-c--safe-c-examples) |

Runnable examples for every item in the table are further down in [C+ & Safe-C Examples](#-c--safe-c-examples).

## 🆕 New alpha release (`v0.5.0-alpha`) - try it out

**C+ 0.5.0-alpha** bundles the `c+` compiler toolchain and the full C+ SDK in every release archive on the [GitHub Release page](https://github.com/haseeb-heaven/c-plus/releases/tag/v0.5.0-alpha) · [CHANGELOG.md](CHANGELOG.md).

- C source and C ABI preserved (`--strict` / `--legacy-c`).
- Standard C stdlibs work unmodified; C++-syntax Modern C+ is supported.
- Modern C+ stdlibs (`stdlib/`, CTL, Safe-C `_s`) are optional, with zero-heap arenas/datastacks.
- Compiler tarball and SDK `.zip` for linux x86_64/arm64, macOS arm64/x86_64, Windows x86_64/arm64.
- Linux `.deb` and `.pkg.tar.zst` + `PKGBUILD`, built from the same installed stage.

```sh
tar -xzf cplus-v0.5.0-alpha-macos-arm64.tar.gz
export PATH="$PWD/bin:$PATH"
c+ --version   # C+ 0.5.0-alpha

# Debian / Arch users can install the packaged tree instead:
#   sudo dpkg -i cplus_0.5.0-alpha_amd64.deb
#   sudo pacman -U cplus-0.5.0_alpha-x86_64.pkg.tar.zst
```

Using C+ from a project of your own — install, `find_package(cplus CONFIG)` or
`pkg-config`, build — is covered in [docs/INTEGRATING.md](docs/INTEGRATING.md),
with a buildable [CMake consumer example](examples/integration/cmake-consumer).

## 🚀 Quick start

**Requirements:** CMake, a C++20 compiler, and LLVM/Clang development packages.

```sh
git clone -b alpha-version https://github.com/haseeb-heaven/c-plus.git
cd c-plus
cmake -S . -B build
cmake --build build --target c+ -- -j4
./build/c+ examples/stdlibs/example_001_print_scan.cp -o /tmp/ex && /tmp/ex
```

`./build/c+` is the binary you just built from source; once the compiler is installed on your `PATH`, invoke it as `c+`.

### CLI

`c+` is a gcc-style compiler driver: flags and input files may appear in any
order.

| Command | Action |
|:--|:--|
| `c+ file.cp -o app` | Compile and link |
| `c+ file.cp` | Compile and link to `a.out` |
| `c+ -c file.cp -o file.o` | Compile to an object file |
| `c+ -fsyntax-only file.cp` | Check source without writing output |
| `c+ fmt [-i\|--check] file.cp` | Format C+ source to stdout (`-i` rewrites in place, `--check` exits 1 if it is not formatted) |
| `c+ -c file.cp -o file.o -MMD` | Also write make-style header dependencies to `file.d` (`-MF <file>` / `-MT <target>` override) |
| `c+ --help` | Show every driver option |

## 🚀 C+ & Safe-C Examples

### Modern C+ CTL / STL ([`examples/stdlibs/`](examples/stdlibs/README.md))

Zero-heap containers (`array`, `vector`, `string`, `map`, `set`), `print`/`scan` I/O, `try`/`catch`, and deterministic RAII cleanup — no `std::`, no `malloc`/`free`:

```cp
#include "stdlib/ctl/array.hp"
#include "stdlib/ctl/vector.hp"
#include "stdlib/ctl/string.hp"
#include "stdlib/ctl/map.hp"

int main(int argc, char **argv) {
    (void)argv;
    array<int, 3, stack> arr = {10, 20, 30};
    println("Array: {}", arr);                 // Array: [10, 20, 30]

    vector<int, data_stack> nums;
    nums.push(1);
    nums.push(2);
    size_t len = nums.length();
    println("Vector: {} (len={})", nums, len);

    string<arena> name = "Hello";
    name.append(", C+!");
    println("Greeting: {}", name);

    map<int, int, arena> scores;
    scores.insert({1, 95});
    println("User 1 score: {}", scores.at(1));

    size_t idx = (size_t)argc + 9u;
    try {
        println("{}", arr.at(idx));
    } catch (Exception err) {
        println("Caught: {}", err.message);
    }
    return 0;
}
```

```sh
c+ --no-werror examples/stdlibs/example_002_arrays.cp -o /tmp/ex && /tmp/ex
```

### Language tour: `class`, constructors & RAII `drop()` ([`example_011_language_tour.cp`](examples/stdlibs/example_011_language_tour.cp))

```cp
#include "stdlib/ctl/array.hp"

class Counter {
    int value;

    Counter(int start) { this->value = start; }
    void add(int amount) { this->value += amount; }
    int get(void) { return this->value; }
    void drop(void) { println("Counter drop value={}", this->value); }
};

int main(void) {
    Counter counter = Counter(10);
    counter.add(5);
    println("counter={}", counter.get());
    return 0;   /* Counter.drop() runs deterministically at scope exit */
}
```

```sh
c+ examples/stdlibs/example_011_language_tour.cp -o /tmp/ex11 && /tmp/ex11
```

**Method bodies must name their own fields as `this->field`.** There is no
implicit member access: a bare `value` inside a method is an ordinary
identifier that resolves to file scope, so it is `error: use of undeclared
identifier 'value'` unless a global of that name exists — and if one does, the
bare name silently means the global, not the field. The rule keeps the C
lowering readable as well, since `class Counter` becomes `struct Counter` plus
free functions taking `self` (`int Counter_get(Counter *self)`), where the
member has to be reached through `self` anyway. It holds for class templates
too. See [#323](https://github.com/haseeb-heaven/c-plus/issues/323).

### Safe-C `_s` ([`examples/safelibs/`](examples/safelibs/README.md))

Drop-in bounds-checked and allocation-tracked C APIs (`stdlib/safe/`). Just include `"stdlib/safe/..."` — `c+` automatically links `libcplus_safecrt.a` and `libcplus_hardened.a` with no extra flags required:

```c
#include "stdlib/safe/safe_alloc.h"
#include "stdlib/safe/safe_string.h"
#include "stdlib/io.hp"

int main(void) {
    int *nums = (int *)calloc_s(4, sizeof(int));
    if (!nums) return 1;
    nums[0] = 42;

    char buf[32] = {0};
    strcpy_s(buf, sizeof(buf), "Hello");
    strcat_s(buf, sizeof(buf), ", SafeLibs!");
    println("buf='{}' count={} bytes={}", buf, ptr_count_s(nums), ptr_size_s(nums));

    free_s(nums);
    return 0;
}
```

```sh
c+ examples/safelibs/example_001_alloc_s.cp -o /tmp/ex_s && /tmp/ex_s
```

### Nested owning CTL containers (`v0.3.1-alpha`)

Policy-backed STL/CTL containers support deep-cloned, RAII-released nested owning elements across `arena`, `stack`, and `data_stack` ([`tests/cplus_stl/examples/template_nested_owning.cp`](tests/cplus_stl/examples/template_nested_owning.cp)):

```cpp
#include "stdlib/ctl/ctl.hp"

int main(void) {
    vector<string<arena>, data_stack> labels;
    string<arena> s = "alpha";
    labels.push(s);

    vector<vector<int, stack>, arena> matrix;
    vector<int, stack> row;
    row.push(10);
    row.push(20);
    matrix.push(row);

    map<int, vector<int, stack>, arena> by_id;
    by_id.set(7, row);

    unordered_map<string<arena>, vector<int>, data_stack> by_name;
    vector<int> pair;
    pair.push(101);
    by_name.set("pair", pair);
    return 0;
}
```

See [examples/README.md](examples/README.md) for the full runnable list (`examples/stdlibs/`, `examples/safelibs/`, `examples/cplus_stl/`, `examples/modern_c_ports/`).

## 🎨 Apps and games

The apps and games that used to live here — the GUI apps (Nuklear, microui,
olive, stb demos, sokol demos, cedit, the DOOM/BLOOM port), the calculator and
media proofs, and the Pac-Man / Retro Maze 3D / Snake / Maze 3D / tic-tac-toe
games — now live in the C+ Apps & Games Showcase:
**[haseeb-heaven/awesome-c-plus](https://github.com/haseeb-heaven/awesome-c-plus)**.

This repository keeps the language examples: `examples/stdlibs/`,
`examples/safelibs/`, `examples/cplus_stl/`, `examples/modern_c_ports/` — see
[examples/README.md](examples/README.md).

### UI libraries and backends C+ supports today

- **SDL3 + Nuklear** (`stdlib/gui.hp`, `stdlib/gfx_nuklear.hp`, `stdlib/nuklear_cpp.hp`) — immediate-mode desktop GUI with Nuklear widgets drawn through the official SDL3 renderer. Needs SDL3 installed and the vendored Nuklear objects linked once. Use when: you want a native window with buttons, sliders, text fields and checkboxes over SDL3. Sample: [tests/stdlib/graphics_desktop/nuklear_smoke.cp](tests/stdlib/graphics_desktop/nuklear_smoke.cp)  
- **microui + SDL3** (`stdlib/gfx_microui.hp`) — a much smaller immediate-mode 2D GUI with its own SDL3 renderer backend. Build `stdlib/microui/microui.c` and the backend once, then link SDL3. Use when: you want a tiny widget/layout stack and less code than Nuklear. Sample: [tests/stdlib/graphics_desktop/microui_smoke.cp](tests/stdlib/graphics_desktop/microui_smoke.cp)  
- **SDL3 direct** (`stdlib/window.hp`, `stdlib/input.hp`, `stdlib/graphics.hp`, `stdlib/gfx_sdl3.hp`) — plain window lifetime, keyboard/mouse input and a 2D renderer/surface API with no widget layer. Needs SDL3 (`pkg-config sdl3`). Use when: you draw your own UI or scene and only need window, event and raster primitives. Sample: [tests/stdlib/gfx_sdl3/self_contained.cp](tests/stdlib/gfx_sdl3/self_contained.cp)  
- **GTK4 + GtkSourceView** (`examples/gtk4_editor/`) — a plain-C shim with a C+ facade (`gtk4_desktop_app`) for native GTK4 windows, menu bar, toolbar, file explorer and a GtkSourceView editor with C+ syntax highlighting. Built and smoke-tested on macOS so far; Linux and Windows are documented only, and GTK4 plus GtkSourceView 5 must be installed. Use when: you need native desktop chrome (menus, dialogs, real text editor) rather than in-window immediate-mode widgets. Sample: [examples/gtk4_editor/main.cp](examples/gtk4_editor/main.cp) ([build notes](examples/gtk4_editor/README.md))  
- **WebGPU** (`stdlib/webgpu.hp`) — exposes the standard WebGPU C API (`WGPUDevice`, `wgpu*`) with a small C+ facade for instance lifetime, string views and async adapter/device requests. In the browser target the Emscripten `emdawnwebgpu` port supplies the header; natively you supply Dawn or wgpu-native. Use when: you need GPU rendering or compute from C+, in the browser or against a native WebGPU implementation. Sample: [tests/wasm-emscripten/probes/webgpu.cp](tests/wasm-emscripten/probes/webgpu.cp)  
- **WebAssembly / browser canvas** (`--target=wasm32-emscripten`, `website/playground/`) — C+ compiles to WebAssembly, and SDL3 windows map to an HTML canvas so the SDL3 backends above run in a page. The playground at `website/playground/` runs C+ in the browser with the bundled WASM compiler. Use when: you want a UI that runs in a web page with no native install. Sample: [tests/wasm-emscripten/probes/gfx_sdl3_pixels.cp](tests/wasm-emscripten/probes/gfx_sdl3_pixels.cp) (draws into a browser canvas) and [website/playground/index.html](website/playground/index.html)  
- **Headless widgets** (`stdlib/widgets.hp`) — a deterministic widget core (layout, hit testing, text serialization) with no window system, threads or callbacks. Backed by explicit `error *` diagnostics and allocator-aware storage. Use when: you need to test or generate layouts without a display and hand the resulting bounds to any renderer. Sample: [tests/stdlib/widgets/test_widgets.cp](tests/stdlib/widgets/test_widgets.cp)

There is no terminal/ANSI UI library or raw framebuffer backend in this repository today.

## ▶️ Click-to-play gallery

The **live showcase** now lives in the [awesome-c-plus](https://github.com/haseeb-heaven/awesome-c-plus) repository: the [click-to-play gallery](https://haseeb-heaven.github.io/awesome-c-plus/showcase/) lists the showcase projects (with real WebAssembly builds that run in the browser) and the runnable C+ example demos, each with its source link and exact run command.

- **Runs in browser** — the stdlib, SafeLibs, C+ STL and terminal tic-tac-toe examples open in this site's [WASM playground](https://haseeb-heaven.github.io/c-plus/playground/) and execute there.
- **Native only** — showcase apps and games (Pac-Man, Retro Maze 3D, Olive 2D, Nuklear/microui, sokol, stb and the media apps) live in [awesome-c-plus](https://github.com/haseeb-heaven/awesome-c-plus) and need SDL3, raylib, sokol or FFmpeg (or a window), so the gallery shows a real screenshot, the reason and the local command instead of a dead Play button.

Every example is built and executed end to end by `sh tests/examples/run_all.sh` (wired into `.github/workflows/examples.yml`, `EXAMPLES_ALL 6 6 0 0`).

## 📚 Examples index

The full index of every runnable example is [`examples/README.md`](examples/README.md) (interactive gallery: [`examples/index.html`](examples/index.html), regenerated by `python3 examples/generate_index.py`). The click-to-play gallery with in-browser vs native-only badges is the [awesome-c-plus showcase](https://haseeb-heaven.github.io/awesome-c-plus/showcase/).

- [`examples/stdlibs/`](examples/stdlibs/README.md) — 11 Modern C+ stdlib examples: [print/scan](examples/stdlibs/example_001_print_scan.cp), [arrays](examples/stdlibs/example_002_arrays.cp), [vectors](examples/stdlibs/example_003_vectors.cp), [strings](examples/stdlibs/example_004_strings.cp), [deque/list](examples/stdlibs/example_005_deque_list.cp), [stack/queue](examples/stdlibs/example_006_stack_queue.cp), [maps/sets](examples/stdlibs/example_007_maps_sets.cp), [try/catch](examples/stdlibs/example_008_try_catch.cp), [RAII](examples/stdlibs/example_009_raii_scope.cp), [text I/O](examples/stdlibs/example_010_text_io_files.cp), [language tour](examples/stdlibs/example_011_language_tour.cp)
- [`examples/safelibs/`](examples/safelibs/README.md) — 6 Safe-C `_s` examples: [alloc](examples/safelibs/example_001_alloc_s.cp), [memory](examples/safelibs/example_002_memory_s.cp), [strings](examples/safelibs/example_003_string_s.cp), [format](examples/safelibs/example_004_format_s.cp), [file I/O](examples/safelibs/example_005_file_io_s.cp), [drop-in](examples/safelibs/example_006_safe_c_dropin.cp)
- [`examples/cplus_stl/`](examples/cplus_stl/README.md) — full CTL container showcase and allocator policies (`arena`, `pool`, `data_stack`)
- [`examples/stdlib_migration/`](examples/stdlib_migration/) — [modern_string.cp](examples/stdlib_migration/modern_string.cp): `string<data_stack>` with a data stack and one-store RAII scope
- [`examples/modern_c_ports/`](examples/modern_c_ports/README.md) — 30 standalone C11 sample ports and the [olive.c 2D software renderer](examples/modern_c_ports/olive_demo/README.md)

The GUI, game and media apps listed in earlier versions now live in the
[awesome-c-plus showcase](https://github.com/haseeb-heaven/awesome-c-plus).

## 🛡️ Safety architecture

C+ applies checks at more than one stage. The compiler rejects violations it can prove before execution. Runtime instrumentation catches supported violations that depend on values only known while the program runs. Safer library interfaces add checks at API boundaries.

```mermaid
flowchart TD
    A[C+ source] --> B[C+ lexer and rewriter]
    B --> C[C+ static analysis]
    C --> D{Provable violation?}
    D -->|Yes| E[Compile-time diagnostic]
    D -->|No| F[RAII and ownership lowering]
    F --> G[Generated C and C+ runtime]
    G --> H[Clang checks and UBSan]
    H --> I[LLVM optimization and code generation]
    I --> J[Native executable]
    J --> K{Runtime violation?}
    K -->|Yes| L[Diagnostic and fail-fast exit]
    K -->|No| M[Continue execution]
    N[C+ standard and safer libraries] -.->|Checked API boundaries| G
```

### 1. Compile-time safety — C+ analysis + Clang

Before native code generation, C+ rewrites its language extensions and runs static checks. Its current checks include:

- Provable constant and supported counted-loop out-of-bounds array accesses.
- Supported provable null dereferences.
- Ownership copies, use-after-move and borrowed-pointer escape checks.
- Data-race and lock-discipline checks promoted to errors in `--strict` (`[CPLUS-RACE]`, `[CPLUS-BORROW]`, `[CPLUS-FFI]`): shared-global writes from a thread entry, one object passed to two threads, a stack borrow passed to a thread, an unbalanced unlock, and inconsistent lock order. These are shape-based checks, not a happens-before analysis — see [data-races.md](docs/spec/models/data-races.md).
- Selected Clang diagnostics promoted to errors, such as array bounds and uninitialized reads.
- Deterministic cleanup insertion for supported resource scopes.

Clang handles C parsing, type checking and diagnostics. LLVM handles optimization and native code generation. **LLVM is not, by itself, a proof that a program is memory-safe.**

### 2. Runtime safety — instrumentation + C+ runtime

Some invalid values cannot be known at compile time. Safe builds use Clang's supported sanitizer instrumentation, including undefined-behaviour, bounds, null and alignment checks. The C+ runtime also provides:

- Checked array-index and pointer helpers.
- Managed allocation tracking and allocation-size metadata.
- Detection of managed double-free and invalid release.
- Explicit checks that a managed allocation is still live.
- Reverse-order cleanup for managed allocations and resource destructors.
- Fail-fast diagnostics with deterministic exit codes.

```mermaid
flowchart TD
    A["Runtime input / computed index"] --> B["Instrumented array access"]
    B --> C{"Index within bounds?"}
    C -- Yes --> D["Perform access"]
    C -- No --> E["UBSan / C+ runtime diagnostic"]
    E --> F["Abort: non-zero exit"]
```

### 3. Standard library and safer APIs

The library layer reduces common risks at the point where programs use APIs:

- `String` uses managed storage and scope cleanup.
- `IntVec` tracks length and capacity.
- Format-free `print` / `scan` helpers reduce format-string mistakes; string input is bounded.
- Checked library functions validate supported sizes, arguments and operation results.

The standard library and hardened libc are **in progress**, not a complete ISO C replacement. Library checks complement compiler analysis; they do not make arbitrary raw pointers safe. See [Issue #22](https://github.com/haseeb-heaven/c-plus/issues/22) and [PR #17](https://github.com/haseeb-heaven/c-plus/pull/17).

### 4. Two library models — checked vs modern (issue #250)

- **CHECKED `_s`** — plain C wrappers under `stdlib/safe/`; checked heap, capacity proven at each call; exported C ABI and legacy symbols unchanged. Use when hardening existing C source, public C boundaries or precompiled C libraries you cannot rewrite.
- **MODERN Goose-style C+** — `.hp` modules with RAII `drop()`, datastack/arena allocation, one-store release and stable handles. Use when writing new C+ source where you own the call sites and want no per-object malloc on the hot path.

Neither is a complete ISO C replacement: the checked layer covers a catalogued
subset, and "no heap" is an opt-in policy for C+ source, not a claim about C or
library internals. Full map in the
[migration overview](examples/stdlib_migration/), call-by-call choices in the
[compatibility matrix](docs/SAFE_S_COMPATIBILITY_MATRIX.md), and verification in
the [ABI gate](docs/abi/STRICT_C_ABI_BOUNDARY.md) / `tests/compiler/abi_gate/run.sh`.

## 🧪 Safety examples

The following examples show the difference between a violation that can be proven before execution and one that is only known at runtime.

**A. Compile-time rejection - known out-of-bounds loop**

```c
static int grid[4][4];

int main(void) {
    for (int cell_index = 0; cell_index < 20; cell_index++) {
        grid[cell_index / 4][cell_index % 4] = cell_index;
    }
    return 0;
}
```

The C+ static-bounds check proves that the loop reaches row 4 in a four-row
array and reports an out-of-bounds compile error. No executable is produced.

**Compiler output**

```text
c+ demo.cp -o demo
demo.cp:5:13: error: [CPLUS-BOUNDS] constant array index 4 is outside the bounds of 'grid'
          grid[cell_index / 4][cell_index % 4] = cell_index;
              ^
help: array contains 4 elements; valid indices are 0..3
```

**B. Runtime rejection - index only known during execution**

```c
#include <stdio.h>

static volatile int runtime_index = 7;

int main(void) {
    int values[4] = { 10, 20, 30, 40 };

    printf("valid: %d\n", values[2]);
    printf("invalid: %d\n", values[runtime_index]);
    puts("This line must not be reached");
    return 0;
}
```

The `volatile` value prevents the compiler from treating the index as a
known constant. The program compiles, but the instrumented runtime detects
the invalid index and terminates with a diagnostic; the final line never
executes.

**Runtime output**

```text
valid: 30
C+ error: index 7 is outside the bounds of 'values' (length 4)
Abort trap: 6
```

## Why C+ is not just strict C

Strict C catches syntax and type errors. C+ adds **compile-time proof**,
**runtime guards**, and a **no-heap datastack model inspired by GooseLang**:
scoped arenas with one-store release, so most code never calls malloc.

- `values[20]` on `int values[4]` — caught at compile time — `[CPLUS-BOUNDS]` error, no binary.
- `message[0xFFFFF]` on a string literal — caught at compile time — bounds error (proven extent).
- `item` used after `cplus_free(item)` — caught at compile and run time — `[CPLUS-FREE]` refusal, trap 104.
- datastack frame overflow — caught at run time — chained block, never overflows.
- view after owner reset — caught at run time — stale token fails the view's `is_live()` check.

**1. Compile-time bounds**

```c
int main(void) {
    int values[4] = { 0 };
    const int index = 20;

    values[index] = 1;
    return 0;
}
/* error: [CPLUS-BOUNDS] constant array index 20 is outside the bounds of 'values' */
```

**2. String-literal extent**

```c
#include <stdio.h>

int main(void) {
    const char *message = "Heaven";
    const int offset = 0xFFFFF;

    printf("%c\n", message[offset]);
    return 0;
}
/* error: [CPLUS-BOUNDS] [CPLUS-SAFE-BOUNDS] array index 1048575 is outside the bounds of string literal 'message' (extent 7) */
```

**3. Use after free**

```c
#include "stdlib/safe/safe_c.h"

int main(void) {
    int *item = (int *)malloc_s(sizeof(int));

    free_s(item);
    *item = 3;
    return 0;
}
/* error: [CPLUS-LIFETIME] [CPLUS-SAFE-LIFETIME] use-after-free: dereference of released pointer 'item' */
```

**4. Datastack (no heap, GooseLang-style)**

```cpp
#include "stdlib/datastack.hp"

int main(void) {
    datastack<int> memory;
    int *first = memory.allocate();
    int *second = memory.allocate();

    *first = 10;
    *second = 20;

    memory.deallocate(second);   /* LIFO: top allocation first */
    memory.deallocate(first);    /* raw storage reclaimed, no free() */
    return 0;
}
```

**5. Stale view after reset**

```cpp
#include "stdlib/string.hp"

int main(void) {
    string text = string("Hello, world");
    string_view view = text.to_view();   /* owner-bound borrowed view */

    text.clear();                        /* reset: retires the view token */
    if (view.is_live() == 0) {
        /* false: the stale view fails closed; data() is NULL */
    }
    text.drop();
    return 0;
}
```

## Why choose C+

- **Same C source:** `.cp` files stay C-compatible; `LEGACY` keeps your bytes unchanged. Existing C libraries link as-is.
- **Same C ABI:** `sizeof`/`alignof` of C structs, unions and raw pointers never change. Metadata lives in side tables, so raylib/Nuklear/SDL3 just work.
- **Compile-time + runtime safety:** proven bounds/lifetime diagnostics before execution, then runtime guards and a live-pointer table after it.
- **Not Rust-style safety:** borrow checking would need pointer/layout changes and break the C ABI. C+ uses GooseLang-style side tables and scoped arenas instead.
- **No heap by default:** datastack arenas bump-allocate and rewind with one store; RAII `drop()` is deterministic. No GC, no malloc on the hot path.
- **Fast where it counts:** measured datastack bump allocation `22 ns/op` vs checked heap `75 ns/op` (and `49 ns/op` vs `19.43 ns/op` raw in small hardened-allocator loops). Guards have a cost (`--release --sanitize=none` opts out); see [Benchmarks](#-benchmarks-and-proof-measured-this-host).

## 📊 Development status

- **Compile-time checks** — 🟡 implemented for a documented subset.
- **Runtime checks** — 🟡 UBSan plus C+ runtime checks.
- **RAII and managed memory** — 🟡 implemented with documented limits.
- **Standard / safer libraries** — 🟡 partial; expanding.
- **Strict safe mode** — 🚧 enforcement and coverage in progress.

> **Honest scope.** The standard library and hardened libc are **in progress**,
> not a complete ISO C replacement. Library checks **complement** compiler
> analysis; they do **not** make arbitrary raw pointers safe. C+ is an
> experimental C-compatible language, not a proof of full memory safety.
> Details and open work: [Issue #22](https://github.com/haseeb-heaven/c-plus/issues/22)
> and [PR #17](https://github.com/haseeb-heaven/c-plus/pull/17).

> **Experimental alpha — not production-ready.**

## ⚡ Benchmarks and proof (measured, this host)

All workloads are checksum-verified. Identical checksums across all builds guarantee no computation was eliminated.

### Cross-language benchmark — one row per language (macOS arm64, checksum-verified)

Identical integer-mix + 2-field struct loop anchored on the runtime argument count (`N = base + (argc - 1)` to prevent compile-time folding), 8B iterations per timed run so each timed run lasts 10.5–15.4 s on this host, 1 warmup + 5 timed runs median (interleaved rounds), measured 2026-12-24 on Apple Silicon arm64 (C+ 0.3.3-alpha, loaded host). Every build printed the same checksum: `3187699423751928313`. Each language uses its own optimised build:

| Language | Optimised build | Compile | 8B median (s) | ns/iter | Checksum verified |
|---|---|---:|---:|---:|---|
| C++ | `clang++ -std=c++20 -O2` | `0.154s` | `15.132s` | `1.891` | yes |
| Rust | `rustc -C opt-level=3` | `0.117s` | `15.393s` | `1.924` | yes |
| C | `/usr/bin/clang -O2` | `0.049s` | `12.498s` | `1.562` | yes |
| C+ | `c+ --release` (safe guards) | `0.304s` | `12.492s` | `1.561` | yes |
| C3 | `c3c compile -O3` | `0.978s` | `13.195s` | `1.649` | yes |
| Zig | `zig build-exe -O ReleaseFast` | `5.408s` | `13.367s` | `1.671` | yes |
| Go | `go build` | `2.031s` | `11.287s` | `1.411` | yes |
| Goose | `goose build -O2` | `0.090s` | `10.999s` | `1.375` | yes |
| Blood | `blood build --release --opt 3` | `0.356s` | `11.307s` | `1.413` | yes |
| C (GCC) † | `gcc-14 -O2` | `0.161s` | `15.422s` | `1.928` | yes |
| FTLC (C) † | `ftlc` default (`-O3`) | `0.017s` | `16.132s` | `2.017` | yes |

Compile time is the median of 3 builds (Go and Blood are clean builds, since both reuse compiler caches). Toolchain versions on this host: clang 23.1.8, Apple clang 21.0.0, rustc 1.100.1, c3c 0.8.7, Zig 0.17.1, Go 1.21.1, Goose v2026.4, Blood 0.0.20, C+ 0.3.3-alpha. † The GCC and FTLC rows are from the 2026-12-26 four-compiler measurement below (C+ 0.4.0-alpha, 12 clean builds, 10 timed runs); the other rows are the 2026-12-24 round.

### C+ vs GCC, Clang and FTLC — four-compiler comparison (macOS arm64, measured 2026-12-26)

Two checksum-verified plain-C programs that all four compilers accept: the 8B loop (`benchmarks/ftlc/bench8b.c`, checksum `3187699423751928313`) and `benchmarks/bounds_sum.c` (60M masked dynamic-index loads, output `bounds_sum 1350000000`). **Correctness first:** all five builds produced identical stdout and exit code 0 before any timing was taken. Compile time is the median of 12 clean builds (two sessions of 6, `nice -n 10`, each removing the output first); runtime is the median of 10 (8B) / 30 (`bounds_sum`) interleaved timed runs from two sessions, with min–max spread. Host: Apple M2, 8 cores (4P+4E), 8 GiB, macOS 27.2.1, **loaded shared host** (1-minute load 8.3–10.4, one session peaked at 39.5 between rounds).

| Program | Optimised build | Compile median | Run median | Run min–max | Binary size |
|---|---|---:|---:|---:|---:|
| 8B loop | `/usr/bin/clang -O2` (Apple clang 21.0.0) | `0.076s` | `12.103s` | `11.491–14.478s` | `33,440 B` |
| 8B loop | `c+ --release` (safe guards) | `0.490s` | `11.964s` | `11.538–13.539s` | `84,416 B` |
| 8B loop | `c+ --release --legacy-c` | `0.184s` | `12.153s` | `11.526–13.878s` | `33,448 B` |
| 8B loop | `gcc-14 -O2` (GCC 14.2.0) | `0.161s` | `15.422s` | `14.300–16.297s` | `33,440 B` |
| 8B loop | `ftlc` default (`-O3`) | `0.017s` | `16.132s` | `15.675–18.965s` | `49,856 B` |
| `bounds_sum` | `/usr/bin/clang -O2` | `0.069s` | `0.0355s` | `0.0320–0.0471s` | `33,592 B` |
| `bounds_sum` | `c+ --release` (safe guards) | `0.511s` | `0.0411s` | `0.0371–0.0551s` | `84,456 B` |
| `bounds_sum` | `c+ --release --legacy-c` | `0.187s` | `0.0344s` | `0.0320–0.0541s` | `33,592 B` |
| `bounds_sum` | `gcc-14 -O2` | `0.128s` | `0.0307s` | `0.0273–0.0359s` | `33,456 B` |
| `bounds_sum` | `ftlc` default (`-O3`) | `0.012s` | `0.0238s` | `0.0215–0.0306s` | `49,856 B` |

**What FTLC is and is not.** [FTLC](https://github.com/rysana-os/ftlc) 0.4.23 (Rysana's C23/C++23 compiler, installed with `curl -fsSL https://ftlc.sh | bash`) ran as the experimental `a64-macos` build. It compiled the same plain-C sources as GCC and Clang; it does **not** compile C+ and is not a reference for C+ safety, ownership or RAII. FTLC links its own static runtime, so its binary size and runtime baseline are not directly comparable to the system-libc builds. Only the numbers measured here are reported — no advertised FTLC figures.

**Toolchains and flags.** `gcc-14 -O2` (Homebrew GCC 14.2.0_1; `-mmacosx-version-min=27.0` was added only because GCC 14's assembler invocation passes `18.0` to Apple clang 21 and fails — not an optimisation flag), `/usr/bin/clang -O2` (Apple clang 21.0.0; Homebrew clang 23.1.8 is also installed), `ftlc` default (no `-O` flag; the default is `-O3`), `c+ build <src> --release` (C+ 0.4.0-alpha) and `c+ build <src> --release --legacy-c` (with `DYLD_LIBRARY_PATH` pointing at a `libz3.5.4.dylib` shim for Homebrew `z3` 5.5.0 — the prebuilt `c+` links `libz3.5.4`). Raw samples, the harness and codegen notes are in [`benchmarks/ftlc/`](benchmarks/ftlc/).

**Codegen inspected** (`-S` for GCC/Clang/C+, `llvm-objdump -d` for FTLC — `ftlc -S` has no listing for `a64-macos` yet). The 8B loop is a scalar loop-carried dependency on every compiler: GCC and Clang emit the same 7-instruction body (`madd`, `lsr`, `add`, `eor`, `add`, `add`, `cmp`/`bn`), C+ `--legacy-c` is instruction-identical to Clang, C+ safe keeps that loop without sanitizer checks, and FTLC emits a 2x-unrolled scalar loop. For `bounds_sum`, GCC/Clang emit one masked load per iteration; C+ safe keeps its explicit bounds check (`adds x2, x9, w11, uxtw #2; b.hs`) and signed-overflow check (`adds x11, x1, x2; b.vs`) inside the loop, which is its measured overhead; FTLC unrolls 2x with two masked loads and no bounds check or stack canary. On this host: C+ safe ≈ Clang on the 8B loop (11.96s vs 12.10s), Clang ≈ C+ legacy > GCC (15.42s) > FTLC (16.13s) there; FTLC is fastest on `bounds_sum` (0.0238s vs 0.0307s GCC, 0.0355s Clang, 0.0411s C+ safe).

### C+ only — per-benchmark breakdown (macOS arm64)

Real end-to-end medians recorded on Apple Silicon arm64 (3 timed runs, host-local; `c+ safe` = runtime guards on, `c+ legacy` = `--legacy-c` without runtime guards, compared against `/usr/bin/clang -O2`). The original `run_bench.sh` and `run_modern_allocators.sh` harnesses were removed with the legacy applications in `a5cec626`; the Blood CLI benchmark harness moved to the showcase with the ports ([`benchmarks/cli-ports/`](https://github.com/haseeb-heaven/awesome-c-plus/tree/develop/benchmarks/cli-ports)):

| Benchmark | `c+ --release` (safe) | `c+ --release --legacy-c` | `clang -O2` | Safe vs C | Legacy vs C |
|---|---|---|---|---|---|
| `alloc_churn` | `0.2409s` | `0.1624s` | `0.0282s` | `8.55x` | `5.76x` |
| `bounds_sum` | `0.0732s` | `0.0301s` | `0.0299s` | `2.44x` | `1.01x` |
| `complex_workload` (scale=100) | `53.1718s` | `39.5518s` | `7.2780s` | `7.31x` | `5.43x` |
| `function_call` | `0.1209s` | `0.1224s` | `0.1194s` | `1.01x` | `1.03x` |
| `integer_compute` | `0.0960s` | `0.0944s` | `0.0945s` | `1.02x` | `1.00x` |
| `method_dispatch` | `0.1060s` | `0.0098s` | `0.0099s` | `10.68x` | `0.99x` |
| `parallel_scale` | `0.0160s` | `0.0175s` | `0.0152s` | `1.05x` | `1.15x` |
| `pointer_chase` | `0.1303s` | `0.0524s` | `0.0524s` | `2.48x` | `1.00x` |
| `raii_loop` | `0.0436s` | `0.0116s` | `0.0119s` | `3.66x` | `0.97x` |

## 🧪 Verify

```sh
./tests/run_tests.sh
```

Passing tests do not prove general memory safety. Review [docs/README.md](docs/README.md), [CHANGELOG.md](CHANGELOG.md), [docs/LIMITATIONS.md](docs/LIMITATIONS.md), and [CXX26_ROADMAP.md](CXX26_ROADMAP.md).

## Design provenance

C+ is a new language designed and handcrafted by me. It was **influenced by the [C3 language](https://github.com/c3lang/c3c) and the [Goose language](https://github.com/aardappel/goose)**:
- **[C3](https://github.com/c3lang/c3c)** — modern C-compatible syntax and diagnostic style.
- **[Goose](https://github.com/aardappel/goose)** (Apache-2.0) — scoped/arena ideas, safe-systems ergonomics, and the cross-language benchmark reference.

## 🤖 AI-assisted development

Heaven created the language design and vision, directed all technical decisions, and personally reviewed and tested the work. </br>
AI assisted with the implementation only and automated testing only.

## 🤝 Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) and [LICENSE](LICENSE).
