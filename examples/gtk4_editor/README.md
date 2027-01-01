# C+ GTK4 editor — backend proof of concept

A C+ application built only on a plain-C GTK4 + GtkSourceView shim, plus the
GtkSourceView language definition that highlights C+ itself. It exists to
measure GTK4 as a candidate backend for a future unified C+ Desktop UI API, not
to replace the SDL3 + Nuklear backend that stays untouched in `stdlib/`.

## Layout

| File | Purpose |
|---|---|
| `gtk4_ui.h` | Plain-C ABI of the shim (`gtk4_*`, opaque handle, no GTK types). |
| `gtk4_ui.c` | The only translation unit that includes `gtk/gtk.h` and `gtksourceview/gtksource.h`. |
| `gtk_app.hp` | C+ public header (`gtk4_desktop_app`), all names descriptive, no `cplus_` prefix. |
| `main.cp` | The C+ application source: interactive editor plus `--smoke` self-test. |
| `lang-specs/cplus.lang` | GtkSourceView 5 definition for C+ (`.cp`, `.hp`). |
| `CMakeLists.txt` | Configure, build, install and test (pkg-config, with a direct header/library fallback for toolchains without it). Verified on macOS; Linux and Windows are documented only. |
| `smoke.sh` | Builds nothing; runs the app in `--smoke` mode and checks the result. Accepts relative or absolute paths. |
| `shim_check.c` | Lifecycle checks for the shim: closed window, pending dialog, NULL handles. |

The C+ analyser never parses a GTK header: `main.cp` sees only `gtk4_ui.h`,
whose functions take `void *` handles and copied strings, and whose callbacks
are one plain C function pointer.

## Build and run (macOS, Homebrew — verified)

The C+ compiler must exist first (the repository's own build puts it in
`build/`); CMake finds it there, or pass `-DCPLUS_EXECUTABLE=/path/to/c+`.

```sh
brew install gtk4 gtksourceview5          # GTK 4.24.2, GtkSourceView 5.22.1 at the time of writing
cmake -S examples/gtk4_editor -B build/gtk4_editor
cmake --build build/gtk4_editor -j 2
./build/gtk4_editor/gtk4_editor examples/gtk4_editor/lang-specs .
sh examples/gtk4_editor/smoke.sh build/gtk4_editor/gtk4_editor build/gtk4_editor
```

The smoke command works from the repository root with a relative binary path
(`smoke.sh` resolves every path against the caller's directory before it
changes to the example source tree), and equally with absolute paths from any
directory. Passing `build/gtk4_editor` as the output directory places
`smoke.log`, `cplus_smoke_saved.cp` and `cplus_smoke_editor.png` there.

`smoke.sh` runs `gtk4_editor --smoke <language-dir> <sample.cp> <saved.cp> <png>
<explorer-root>`, which drives the window, menu bar, toolbar, explorer, editor,
language definition, output panel and save/open, writes a screenshot and prints
`GTK4_POC 0` when every check passed. It also requires the explorer to
enumerate only its root and the first level of a probe tree. An optional third
argument selects the language directory, e.g. to test an installed copy:

```sh
sh examples/gtk4_editor/smoke.sh /opt/gtk4/bin/gtk4_editor /tmp/out /opt/gtk4/share/cplus/gtk4_editor/lang-specs
```

Both CTest entries run the same way:

```sh
ctest --test-dir build/gtk4_editor --output-on-failure   # smoke + shim lifecycle
```

`shim_check` covers what the smoke test cannot reach: every shim call after the
user closes the window, a file dialog that is still pending when the desktop is
closed, and every entry point with a NULL handle.

### Language definition lookup

`cplus.lang` is not compiled into the binary. The application takes the
directory that holds it as its first argument, and falls back to `lang-specs`
relative to the current directory:

- CMake copies `lang-specs/` beside the built binary, so `cd build/gtk4_editor &&
  ./gtk4_editor` works with the default.
- `cmake --install` places the binary in `bin/` and the definition in
  `share/cplus/gtk4_editor/lang-specs`, so an installed run passes that
  directory explicitly:

```sh
cmake --install build/gtk4_editor --prefix "$HOME/.local"
"$HOME/.local/bin/gtk4_editor" "$HOME/.local/share/cplus/gtk4_editor/lang-specs" .
```

The installer and the installed run were exercised on macOS (the installed
binary, started from an unrelated directory with the installed language
directory, reported `language loaded=1 id=cplus` and `GTK4_POC 0`).

## Build (Linux — documented, not verified)

```sh
sudo apt install build-essential cmake pkg-config libgtk-4-dev libgtksourceview-5-dev
```

The same CMake commands apply. When GTK4 or GtkSourceView is missing, CMake
stops with a message naming the missing package and the install command for
Homebrew, Debian/Ubuntu, Fedora and MSYS2. Not built or run on Linux by this
change.

## Build (Windows — documented, not verified)

GTK4 and GtkSourceView 5 are available either through MSYS2
(`mingw-w64-x86_64-gtk4`, `mingw-w64-x86_64-gtksourceview5`, pkg-config based,
same CMake file) or through gvsbuild for MSVC, where pkg-config may be absent:
CMake then looks for `gtk/gtk.h`, `gtksourceview/gtksource.h` and the libraries
under the prefix passed as `-DCPLUS_GTK4_ROOT=<prefix>` (and
`-DGTKSOURCEVIEW_ROOT=<prefix>` if it is installed separately). The MSVC build
passes the discovered library files to `c+` instead of `-L`/`-l` flags, and
`-Wall -Wextra` are only enabled for GCC, Clang and AppleClang. The shim is
plain C11 and uses only GTK4 public API; `gtk_application_set_menubar` is
compiled only for macOS. Not built or verified on Windows by this change.
Packaging must ship the GTK4 runtime libraries and their licenses
(LGPL-2.1-or-later).

## What the proof of concept demonstrates

1. Main window — `GtkApplicationWindow`, 1100x720, presented at open.
2. Menu bar — `GtkPopoverMenuBar` fed from a `GMenu`; on macOS the same model is
   installed as the native application menu bar.
3. Toolbar — a `GtkBox` with `flat` buttons wired to the same actions.
4. File explorer — `GtkListView` + `GtkTreeListModel` + `GtkTreeExpander`,
   directories first, dotfiles hidden, directories lazily enumerated, clicking a
   file loads it into the editor.
5. GtkSourceView editor — line numbers, current-line highlight, tab width 4,
   spaces for tabs, auto indent, matching brackets, `classic` style scheme.
6. C+ syntax highlighting — `lang-specs/cplus.lang`, keywords from the
   compiler's own list, validated with `xmllint --relaxng language2.rng`.
7. Output panel — read-only monospace `GtkTextView` below the editor in a
   vertical `GtkPaned`.
8. File open/save dialogs — `GtkFileDialog` (GTK 4.10+), asynchronous, with a
   C+ source filter; the result reaches the application through the action
   handler (`GTK4_ACTION_FILE_LOADED`, `GTK4_ACTION_FILE_SAVED`).
9. Build — macOS verified; Linux and Windows are documented, not verified here.

Teardown (`gtk4_close`) cancels pending dialogs, destroys the window, drops the
application and frees every owned string. The window and the widgets the shim
caches (menubar, toolbar, explorer slot, editor view, output view and buffer)
are tracked by weak pointers, so closing the window first is safe: the handles
become NULL and every callback completion checks for it. Both tests exit
cleanly after teardown.
