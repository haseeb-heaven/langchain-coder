# GTK4 + GtkSourceView desktop backend — proof-of-concept report

Date: 2027-01-01. Host: Haseeb's MacBook Pro, macOS 27.2.1, arm64, 8 cores.
Everything below was run on this machine; nothing is claimed for a platform it
was not built on.

## 1. Feasibility probe

GTK4 was **not installed** on the laptop at the start (Homebrew had `gtk+3`
3.24.52_1, `glib` 2.90.3, `cairo` 1.18.6, `pango` 1.58.2, `libgedit-gtksourceview`
but no GTK4 and no GtkSourceView 5). It installed offline-free from Homebrew
bottles in 23 s:

```
brew install gtk4 gtksourceview5      # exit 0
# gtk4 4.24.2 (69.1 MB), gtksourceview5 5.22.1 (6.1 MB),
# graphene 1.10.8 (1 MB), pango upgraded 1.58.2 -> 1.59.0 (3.7 MB)
pkg-config --modversion gtk4 gtksourceview-5 glib-2.0
# 4.24.2 / 5.22.1 / 2.90.3
```

The GtkSourceView 5 bottle ships 180 built-in languages and 12 style schemes as
a GResource; `classic` is available and the manager accepts extra search paths.

**Compiler probe.** `c+ -fsyntax-only probe.cp $(pkg-config --cflags gtk4)` where
`probe.cp` includes `<gtk/gtk.h>`:

- default policy: exit 1 with exactly two diagnostics, both inside glib headers —
  `glib/gthread.h:371` and `:494`: `[CPLUS-FFI] mutex is still held on this
  return path; unlock before returning` (warnings are errors by default).
- `--no-werror`: exit 0 in 4.7 s, and a real GTK4 program compiled, linked and
  ran (`gtk_init`, `gtk_window_new`, `gtk_label_new`, 20 main-context
  iterations, exit 0), printing `gtk 4.24.2`.

So on this compiler version the C+ analyser *does* parse GTK4's headers; the
earlier finding that it drowned in large C headers did not reproduce for
GTK4/glib here. The default warning policy still rejects the parse because of
those two glib warnings, and passing `--no-werror` would violate the project
rule against weakening the warning policy. The shim design therefore stands on
policy, isolation and API shape rather than on a parser failure: C+ source never
includes a GTK header, and GTK stays behind one plain-C translation unit.

## 2. What was built

`examples/gtk4_editor/` (2,073 lines of source, 2,210 with the README, at this revision):

| File | Lines | Role |
|---|---|---|
| `gtk4_ui.h` | 106 | Plain-C ABI: opaque `void *` handle, `gtk4_*` functions, copied strings, one C callback. No GTK types. |
| `gtk4_ui.c` | 993 | The only TU that includes `gtk/gtk.h` and `gtksourceview/gtksource.h`. |
| `gtk_app.hp` | 98 | C+ public class `gtk4_desktop_app` with descriptive method names (no `cplus_` prefix). |
| `main.cp` | 237 | C+ application and its `--smoke` self-test. |
| `lang-specs/cplus.lang` | 225 | GtkSourceView 5 (format 2.0) language definition for C+. |
| `CMakeLists.txt` | 221 | Build and install: pkg-config with a direct header/library fallback, platform guards, missing-package fatal message, two CTest entries. |
| `smoke.sh` | 78 | Runs the binary in `--smoke` mode and asserts the result; resolves relative or absolute paths. |
| `shim_check.c` | 115 | Lifecycle checks: closed window, pending dialog, NULL handles. |

C ABI is untouched: the shim is plain C, linked after `c+` compiles the C+
source, exactly like the existing `stdlib/nuklear/nuklear_gui_api.h` +
`nuklear_gui_backend.c` pair.

### Requirement status on this machine

| # | Requirement | Status | Evidence |
|---|---|---|---|
| 1 | Main window | PASS | `GtkApplicationWindow` 1100x720; screenshot. |
| 2 | Menu bar | PASS | `GtkPopoverMenuBar` from `GMenu`; File/Edit/Help visible; same model set as the macOS application menu bar. The macOS global menu placement was not visually inspected. |
| 3 | Toolbar | PASS | `GtkBox` with `flat` buttons New/Open/Save/Check. |
| 4 | File explorer | PASS | `GtkListView` + `GtkTreeListModel` + `GtkTreeExpander`; screenshot shows `gtk4_editor > lang-specs > cplus.lang` expanded. Row activation loads the file. |
| 5 | GtkSourceView editor | PASS | Line numbers, current line, tab 4, auto indent, matching brackets, `classic` scheme. |
| 6 | C+ syntax highlighting | PASS | `cplus.lang` validates against the shipped `language2.rng`; screenshot shows comment/type/keyword/string/number colours; `language loaded=1 id=cplus`. |
| 7 | Output panel | PASS | Monospace `GtkTextView` in a vertical `GtkPaned`; shows the document check. |
| 8 | Open/save dialogs | PARTIAL | `GtkFileDialog` (async, `*.cp *.hp *.c *.h` filter) is wired to the Open/Save/Save As actions and was called programmatically without error; nobody clicked the native macOS panel in an automated test. Path-based open/save is verified (the smoke test saves and byte-compares the buffer). |
| 9 | Windows/macOS/Linux build | PARTIAL | macOS: CMake configure + build + smoke + install PASS. Linux: CMake + package list documented, not run. Windows: MSYS2/gvsbuild notes only, not run. |

Command evidence (exit codes as printed):

```
cmake -S examples/gtk4_editor -B build/gtk4_editor && cmake --build ... -j 2   # exit 0
sh examples/gtk4_editor/smoke.sh build/gtk4_editor/gtk4_editor build/gtk4_editor
part window=1 menubar=1 toolbar=1 explorer=1 editor=1 output=1 dialogs=1
language loaded=1 id=cplus
opened .../main.cp characters=7363
GTK4_POC 0
GTK4_POC PASS                                                                  # exit 0
```

Teardown is clean: the first smoke run aborted in `gtk4_close` on a double free
of the menu array; after the fix the process exits 0. Interactive start
(`./gtk4_editor lang-specs .`) stayed alive and exited on SIGTERM with no
critical warnings.

### Build, install and smoke-test wiring (macOS evidence)

- **`smoke.sh` path handling.** The script changes to the example source
  directory before running the binary, so a relative binary path used to fail
  with `build/gtk4_editor/gtk4_editor: No such file or directory` (exit 1). It
  now resolves the binary, output and language directories against the
  caller's directory before changing directory. Verified on macOS:
  - `sh examples/gtk4_editor/smoke.sh build/gtk4_editor/gtk4_editor build/gtk4_editor`
    from the repository root (relative): `GTK4_POC PASS`, exit 0.
  - same script with absolute paths from `/tmp`: `GTK4_POC PASS`, exit 0.
  - `ctest --test-dir build/gtk4_editor`: 1/1 passed.
  - from `examples/gtk4_editor` with `../../build/gtk4_editor/gtk4_editor`:
    `GTK4_POC PASS`, exit 0.
- **Language-definition wiring.** CMake copies `lang-specs/` beside the build
  binary (so the app's default `lang-specs` resolves from the build directory),
  and `cmake --install` writes `bin/gtk4_editor` plus
  `share/cplus/gtk4_editor/lang-specs/cplus.lang`. Verified:
  `cmake --install build/gtk4_editor --prefix /tmp/gtk4-prefix` (exit 0), then
  the installed binary run from `/tmp` with the installed language directory
  through `smoke.sh <bin> <out> <lang-dir>`: `language loaded=1 id=cplus`,
  `GTK4_POC PASS`, exit 0. Passing the copied `lang-specs` from the build
  directory with a relative path also passed. The application still requires
  the language directory as its first argument when it is not run from a
  directory containing `lang-specs`; `main.cp` owns that default and was not
  changed here.
- **CMake portability.** pkg-config is preferred; without it CMake looks for
  `gtk/gtk.h`, `gtksourceview/gtksource.h` and the libraries (including GTK4's
  transitive libraries) under `CPLUS_GTK4_ROOT` / `GTKSOURCEVIEW_ROOT`.
  `-Wall -Wextra` are applied only to GCC, Clang and AppleClang, and the link
  flags passed to `c+` become absolute library paths when pkg-config is absent.
  Verified on macOS: configure/build/smoke with
  `-DCMAKE_DISABLE_FIND_PACKAGE_PkgConfig=TRUE` (fallback path) passed; a
  configure with GTK4 hidden and no root prefix exited 1 with a message naming
  both missing packages and the Homebrew/Debian/Fedora/MSYS2 install commands.
  Linux and Windows were not built or run.

## 3. Integration complexity

- **GTK4 side:** ~60 GTK/GtkSourceView entry points, all inside one 885-line C
  file. The tricky parts are not the widgets but the data models:
  `GtkTreeListModel` needs a `GListModel` factory (`GtkStringList` over absolute
  paths), and `GtkFileDialog` is asynchronous, so the shim has to own the
  result callback and translate it into an action notification.
- **C+ side:** 92-line value class; the application never sees a GTK type.
  The C+ analyser enforces its usual rules (argv subscripts need the
  `__builtin_memcpy` slot copy used elsewhere in the repo).
- **Nuklear side for comparison:** vendored `third_party/nuklear/nuklear.h`
  (31,471 lines) + `nuklear_sdl3_renderer.h` (731) + a 139-line backend + a
  64-line C+ facade. Integration is smaller only because everything is drawn by
  the app: menus, toolbars, trees and dialogs have to be built by hand, and
  there is no accessibility, IME, native menu or native dialog support.
- **Language definition:** 230 lines of XML, hand-written from the keyword list
  in `compiler/Sema/CPlusLexer.cpp` and `compiler/LangFeatures.h`; validated by
  the shipped RELAX NG schema before it was loaded.

## 4. Dependencies

- **macOS (verified):** Homebrew `gtk4` 4.24.2, `gtksourceview5` 5.22.1, plus
  `glib` 2.90.3, `pango` 1.59.0, `cairo` 1.18.6, `gdk-pixbuf` 2.44.8,
  `graphene` 1.10.8, `harfbuzz`, `fontconfig`, `libpng`, `libepoxy` and the X11
  libraries already present. Installation added roughly 80 MB in the Cellar.
  The shim itself has no other dependency.
- **Linux (documented, not run):** `libgtk-4-dev`, `libgtksourceview-5-dev`
  (Debian/Ubuntu names) through pkg-config.
- **Windows (documented, not run):** MSYS2 `mingw-w64-x86_64-gtk4` and
  `mingw-w64-x86_64-gtksourceview5` (pkg-config, same CMake file) or gvsbuild
  for MSVC. No platform-specific code in the shim beyond a `#if __APPLE__`
  block for the native menu bar.
- **Nuklear stack:** SDL3 (zlib) from the system plus vendored Nuklear (MIT /
  public domain) and stb; no runtime dependency beyond SDL3.

## 5. Licensing

GTK4 and GtkSourceView are **LGPL-2.1-or-later**.

- A C+ application that links them dynamically (the normal case here, and what
  Homebrew/MSYS2/distro packages give you) can be licensed however its author
  wants; the LGPL imposes no obligation on the application's own source.
- If the application is distributed with the GTK4/GtkSourceView libraries, the
  distributor must ship the LGPL notice and license text and keep the libraries
  replaceable — dynamic libraries in a bundle satisfy this. Static linking of
  LGPL code into an application binary triggers the relink obligation (ship
  object files or a way to relink); the PoC does not do this.
- The `cplus.lang` definition in this change is original work written for this
  repository, not derived from the GtkSourceView language files, so it carries
  this repository's license.
- The existing Nuklear backend has no such conditions: Nuklear is MIT / public
  domain, SDL3 is zlib.

## 6. Performance expectations

Qualitative, from what was observed; no benchmark is claimed here.

- **Memory:** the GTK4 PoC idled at 121.4 MiB resident (single observation of
  the running 1100x720 app on this machine). GTK4 keeps a complete widget tree,
  CSS engine, font stack and GSK scene graph; an immediate-mode Nuklear app
  keeps one vertex buffer and its own state, so it is expected to stay far
  smaller. Expect tens of MiB, not a few MiB, as the GTK4 baseline.
- **Rendering:** GTK4 draws through GSK (OpenGL on Linux/Windows, Metal-capable
  Cairo/GL path on macOS), only repainting damaged regions; Nuklear redraws the
  full UI every frame on the CPU. For a code editor (static chrome, small
  invalidated areas) GTK4 does less per-frame work; for a game canvas with
  per-frame animation Nuklear's model is the simpler fit.
- **Editing:** GtkSourceView does incremental regex highlighting on its own
  scheduler and is built for multi-megabyte sources; Nuklear has no text engine
  at all.
- **Build time:** the shim compiles in well under a second
  (`cc -std=c11 -Wall -Wextra -c gtk4_ui.c`); the C+ app compiles and links in
  about half a second. Nuklear's single header is slower to compile per TU.
- **Startup:** the smoke run (create window, load the language definition,
  open, save, render a screenshot, pump 80 main-loop rounds) finished in 3.2 s
  wall clock on this machine. A GTK startup is heavier than SDL3's.

## 7. Portability

- GTK4 is strongest on Linux and works natively on macOS (verified here). On
  Windows it depends on MSYS2 or gvsbuild; unverified in this change.
- GtkSourceView 5 is GTK4-only; on older distributions that still package
  GtkSourceView 4 the language definition format differs.
- Accessibility is a clear GTK4 advantage: every widget here is exposed to
  AT-SPI on Linux and NSAccessibility on macOS with roles, names and keyboard
  navigation, and GtkSourceView reports the caret and selection. Nuklear exposes
  no accessibility tree.
- Docking: GTK4 has **no built-in docking**. Options are a plain `GtkPaned`
  layout (used here), or `libpanel` (GNOME's GTK4 panel/docking library, LGPL,
  not evaluated). Nuklear has no docking either.

## 8. Recommendation

Keep both backends. GTK4 is the better candidate for the *editor-grade* desktop
features the requirement lists (native menus, dialogs, accessibility, real text
editing, platform integration): it is the only one of the two that provides
them rather than requiring them to be drawn. SDL3 + Nuklear stays the lighter
option and should remain available unchanged. A unified C+ Desktop UI API should
use this split: one C+ header of descriptive types and calls, two thin C shims
behind it, selected at build time.

## 9. Crash and bug fixes in this revision

The first revision was reverted from `develop` until every crash and bug in
it was fixed. This revision carries the fixes below; each one is a separate
commit with the evidence shown.

| # | Defect | Evidence | Fix |
|---|---|---|---|
| 1 | Closing the window from the UI freed the `GtkWindow` while the shim kept the handle; `gtk4_close` then ran `gtk_window_destroy` on freed memory (Gtk-CRITICAL, then SIGABRT at exit). | Reported in the first revision. | Weak pointer on the window, `gtk4_quit()` so the Quit action only closes it. |
| 2 | After the user closed the window, `gtk4_add_menu`, `gtk4_add_toolbar_button`, `gtk4_set_output`, `gtk4_append_output` and `gtk4_set_explorer_root` dereferenced the freed menubar, toolbar, output buffer and explorer slot: SEGV in `g_action_map_lookup_action`, `g_type_check_instance_cast` and `gtk_text_buffer_set_text`. | AddressSanitizer harness: each call aborts before the fix, returns 0/void after it; `shim_check` (new CTest entry) segfaults with exit 139 against the old shim. | Weak pointers on every widget the shim caches; `rebuild_menubar` and `register_action` reject a missing widget. |
| 3 | `GtkTreeListModel` was created with autoexpand on, so every directory the model loaded expanded in turn: pointing the explorer at `~/.capy` walked the whole tree synchronously and the window stopped responding. | Old build did not finish in 40 s on `~/.capy`; the fixed build scans the root plus its first level (15 directories) in 1.4 s. Smoke test asserts `explorer scanned=2` on a probe tree and reports 4 with autoexpand on. | autoexpand off; the root row is expanded explicitly. |
| 4 | `on_open_ready` / `on_save_ready` carried the raw desktop pointer with no cancellation: a file dialog completing after `gtk4_close` would use freed memory. | Traced: the completion arrives after teardown; it now sees `desktop == NULL`. | Per-dialog request record with a `GCancellable`; `gtk4_close` cancels and detaches it. |
| 5 | Reference leaks from GIR transfer-full returns: `gtk_source_buffer_new`, `gtk_tree_list_row_get_item` (per row bound), `gtk_about_dialog_new`; the failed-`gtk4_open` path leaked the menu and dialog lists. | GIR: `transfer-ownership="full"` for each. The root `GtkStringList` is **not** a leak (`gtk_tree_list_model_new` takes ownership). | Unref each; failed open tears down through `gtk4_close`. |
| 6 | `smoke.sh` failed with a relative binary path because it changes directory first. | Review note 1; `sh smoke.sh build/gtk4_editor/gtk4_editor` exited 1. | Resolve the binary path to absolute like the output directory. |
| 7 | `cplus.lang` highlighted five C++ spellings that C+ does not treat as keywords: `virtual` (rejected by CLS-7), `operator`, `constexpr`, `thread_local`, `noreturn`. | A C+ program declaring all five as variables compiles and prints 15. | Removed; `xmllint --relaxng language2.rng` still validates. |
| 8 | The C+ facade returned `const char *` pointers owned by the shim. | Review note 4. | `language_id`, `text`, `current_path` and `error` return the C+ `string` type. |

Not fixed, and not a crash: GtkSourceView 5.22 ships **no undo API** (no
`gtk_source_buffer_undo`, no `undo` action), so the editor has no undo; and the
app asks nothing before closing a window with unsaved edits.
