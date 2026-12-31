# C+ filesystem APIs: `File`, `Directory`, `Path`

The modern filesystem surface lives in two additive headers:

- `stdlib/file.hp` — the owning `File` class in C+ style, next to the
  unchanged legacy lowercase `file` handle.
- `stdlib/filesystem.hp` — `Path`, `PathList`, `FileMetadata`,
  `DirectoryIterator`, `Directory` and the recursive helpers. It includes
  `stdlib/file.hp` and `stdlib/string.hp`.

Every public name is an ordinary descriptive C+ name; no public symbol uses
the `cplus_` prefix. Owning text crosses the API as a C+ `string` (and
`string::append_bytes` preserves embedded NUL bytes for binary files). Errors
use the shared `error` type from `stdlib/error.hp`, and all operations return
`STDLIB_OK` / `STDLIB_FAIL` (or a documented byte/item count or `-1`).

```cpp
#include "stdlib/filesystem.hp"

int main(void) {
    error err = error();
    Directory directory = Directory("documents");
    directory.create_all(&err);

    File file = File("documents/report.txt");
    if (file.create(&err) == STDLIB_OK) {
        file.write("Hello from C+", &err);
        file.append("\nsecond line", &err);
        file.close(&err);
    }

    string content = file.read_all(&err);
    println("Exists: {} Content: {}", file.exists(), content.c_str());

    Path path = Path("documents/report.txt");
    string name = path.filename();
    string stem = path.stem();
    string extension = path.extension();
    Path parent = path.parent();
    Path joined = parent.join("summary.txt");
    return 0;
}
```

C+ does not lower method calls on constructor temporaries, so assign a class
value to a local first (`Path path = Path("a/b"); path.parent();`), not
`Path("a/b").parent()`.

## `File`

`File` owns its `FILE*` and its path string; `drop()` closes the handle and
releases the path. A zero-initialised or already-closed handle closes nothing.
A failed constructor or open leaves the handle closed.

| Method | Behaviour |
| --- | --- |
| `File(const char *path)` | Stores the path; opens nothing. `path == NULL` becomes `""`. |
| `string path()` / `const char *c_str()` | Owning copy / borrowed C text of the stored path. |
| `int open(const char *mode, error *err)` | Opens the stored path with a stdio mode (`"rb"`, `"w+b"`, `"ab"`). Fails if already open. |
| `int create(error *err)` | Creates or truncates and opens for reading/writing (`"w+b"`). |
| `int create_new(error *err)` | Creates a new file, failing if it already exists (`"wb+x"`). |
| `int close(error *err)` | Flushes and closes; double close is a reported error. |
| `int is_open()` / `FILE *native()` / `int at_end()` | Handle state. |
| `int read(char *buffer, size_t capacity, error *err)` / `int read_bytes(...)` | Read up to `capacity` bytes: byte count, `0` at end of stream, `-1` with `err` set. |
| `string read_line(error *err)` | Owning line without its newline (CRLF stripped); returns `""` at EOF with `err` clear. Check `at_end()` to tell EOF from an empty line. |
| `string read_all(error *err)` | Whole file as an owning binary-safe `string`. An open handle is flushed and rewound first; otherwise the path is opened read-only. |
| `int write(const char *text, error *err)` / `int write_line(...)` | Write NUL-terminated text (optionally with a trailing newline) to the open handle. |
| `int write_all(const char *data, size_t length, error *err)` / `int write_bytes(...)` | Write exactly `length` bytes, looping over partial writes; NUL bytes are data. |
| `int append(const char *text, error *err)` | Appends at end. Opens the path in `"ab"` mode when no handle is open. |
| `int truncate(size_t length, error *err)` | Truncate on the open handle or on the stored path when closed. |
| `int replace(const char *text, error *err)` | Replace the whole file contents; any open handle is closed first. |
| `int exists()` / `int is_file()` | `stat` queries on the stored path (symlink targets are followed). |
| `long long size(error *err)` / `int is_empty(error *err)` | Byte size, or `-1` / error. |
| `int is_readable()` / `int is_writable()` | `access(R_OK / W_OK)` results. |
| `int copy_to(const char *destination, error *err)` | Binary copy; same source and destination is refused; a failed copy removes the partial destination. |
| `int rename_to(const char *destination, error *err)` | Closes any open handle, renames, and updates the stored path on success. |
| `int remove(error *err)` | Closes and unlinks the path. |
| `int seek(long offset, int origin, error *err)` / `long long tell(error *err)` | Positioning on the open handle. |
| `int flush(error *err)` | `fflush` on the open handle. |
| `void drop()` | Deterministic cleanup; safe to call twice. |

## `Path`

`Path` owns a C+ `string` and performs purely lexical operations (no
filesystem access unless stated). Empty paths are valid objects but all
existence queries return `0` and `absolute()` returns an error.

| Method | Behaviour |
| --- | --- |
| `Path(const char *value)` | Stores the path text; `NULL` becomes `""`. |
| `const char *c_str()` / `string to_string()` / `size_t length()` / `int valid()` | Text access. |
| `int exists()` / `int is_file()` / `int is_directory()` | `stat` queries; follow symlinks. |
| `int is_absolute()` / `int is_relative()` | POSIX root test (`"/"`). |
| `string filename()` | Final component; trailing separators are ignored; root and empty paths yield `""`. |
| `string stem()` / `string extension()` | Extension includes its leading dot; a leading dot name (`.profile`) has no extension. |
| `Path parent()` | Lexical parent: `"a/b"` → `"a"`, `"a"` → `""`, `"/a"` → `"/"`, `"/"` → `"/"`. |
| `Path join(const char *other)` | Joins with one separator. An absolute `other` replaces the base (documented rule). |
| `Path normalize()` | Collapses repeated separators, removes `.`, resolves `..` without ever crossing root; a relative path reduced to nothing becomes `.`, and leading `..` is preserved. No symlink resolution. |
| `Path absolute(error *err)` | Normalized absolute path; relative input is joined to `getcwd()`. |
| `Path relative_to(const char *base, error *err)` | Lexical relative path when `base` is an ancestor at a component boundary; the result never escapes `base`. `base` not being an ancestor (or mixing absolute self with relative base `.`) sets an `INVALID` error. Equal paths return `"."`. |
| `void drop()` | Releases the owned string. |

## `Directory`

| Method | Behaviour |
| --- | --- |
| `Directory(const char *path)` | Stores the path; `NULL` becomes `""`. |
| `string path()` / `const char *c_str()` / `Path parent()` | Path text and lexical parent. |
| `int exists()` | `1` when the path is a directory. |
| `int create(error *err)` | Creates one directory; an existing path is an error. |
| `int create_all(error *err)` | Creates every missing component; existing components must be real directories (`stat`), and the root is accepted. |
| `int is_empty(error *err)` | `1` empty, `0` non-empty, `-1` error. |
| `PathList list(error *err)` | Sorted full paths of all entries, excluding `.` and `..`. |
| `PathList list_files(error *err)` / `PathList list_directories(error *err)` | Filtered sorted lists (symlinks are classified by `stat`, so a link to a file lists as a file). |
| `DirectoryIterator iterator(error *err)` | Safe directory iterator. |
| `int rename_to(const char *destination, error *err)` | Renames and updates the stored path on success. |
| `int copy_to(const char *destination, error *err)` | Recursive copy without following symlinks; refuses a destination equal to or inside the source. |
| `int remove(error *err)` | Removes an empty directory (`rmdir`). |
| `int remove_all(error *err)` | Recursive removal on the lexically normalized path; refuses `"/"`, `"."`, `".."` and any path reached through an intermediate symbolic-link component. Symlinks encountered inside the tree are unlinked, never followed. Note: on macOS `/tmp` is a symlink to `/private/tmp`, so use `/private/tmp/...` (or a real path) for recursive removal. |
| `void drop()` | Releases the owned string. |

`PathList` is an owning growable list allocated through the checked allocator:
`size()`, `is_empty()`, `Path at(size_t index)` (out of range returns
`Path("")`), `sort()`, `clear()`, `drop()`.

## `DirectoryIterator`

`DirectoryIterator(const char *path, error *err)` opens the directory and
advances to the first entry. It skips `.` and `..` and owns a copy of the
current entry name, so no pointer into the `readdir` buffer escapes.

- `int valid()` — `1` when an entry is current.
- `int next(error *err)` — advances: `1` valid, `0` end, `-1` error.
- `string name()` / `string path()` — owned entry name / full path.
- `int is_file()` / `int is_directory()` — `stat` queries on the current entry.
- `void drop()` — closes the directory handle and releases owned strings.

## `FileMetadata`

`FileMetadata(const char *path)` takes a one-shot snapshot: `exists()`,
`is_file()`, `is_directory()`, `is_symbolic_link()`, `size()`,
`is_readable()`, `is_writable()`. Type/size follow the symlink target
(`stat`); `is_symbolic_link()` uses `lstat`. A missing path yields `exists()`
`0` and zeroed answers rather than an error. `filesystem_metadata(path)` is a
helper factory returning the same snapshot.

## Behaviour and safety contract

| Property | Behaviour |
| --- | --- |
| Text type | Owning C+ `string` for returned text and stored paths; borrowed `const char *` arguments are only read during the call. |
| Binary data | `File::read_all`, `File::read_line`, `write_bytes` and `string::append_bytes` preserve embedded NUL bytes. |
| Partial reads/writes | `File::read` returns the byte count actually read; `write_bytes`/`write_all` loop until every byte is written or an error is reported. |
| Error record | Every failure sets `err` with a stable category and a message containing the operation, path and `strerror(errno)` when applicable. `err.clear()` resets it between checks. |
| Allocation failure | Checked-allocator failures return `NULL`/`-1` and are reported as `STDLIB_CATEGORY_MEMORY` / `CPLUS_EXIT_RESOURCE`; no abort is introduced by this layer. |
| Path traversal | `normalize()` resolves `..` without crossing root; `remove_all()` and `copy_to()` act only on normalized paths, `remove_all()` checks every intermediate prefix with `lstat` and refuses symbolic-link components, and `relative_to()` refuses any base that is not a component-boundary ancestor; `join()` treats an absolute child as a replacement rather than attaching it. |
| Symlinks | Recursive copy copies a symlink as a symlink on native POSIX (WASI returns an explicit unsupported error); `remove_all` uses `lstat` and unlinks links without following them. Existence/metadata queries use `stat` and describe the symlink target. |
| Resource cleanup | `File`, `DirectoryIterator`, `Path`, `PathList` release their handles/buffers in `drop()`; explicit `drop()` is idempotent and automatic scope-exit cleanup uses the same method. |
| C ABI | No standard C struct, union or pointer layout changes; the legacy `file` class and `fs.hp` helpers keep their existing signatures. |

## WASI

All operations use preview1 capabilities only (`fopen`, `stat`, `mkdir`,
`opendir`, `readdir`, `rename`, `unlink`, `rmdir`, `access`, `getcwd`).
Nothing in the new API calls `mkdtemp()` or `tmpfile()`; the legacy
`fs_mkdtemp()` and `file_temp()` helpers now return an explicit
`CPLUS_EXIT_UNSUPPORTED` error when compiled for WASI instead of referencing
symbols the runtime may not provide.

- **No preopened directory** (the browser sandbox): every operation fails
  cleanly with an IO error (`File::open` reports the underlying errno text),
  queries return `0`, and nothing aborts. `tests/wasm/cases/filesystem_capability.cp`
  pins this.
- **Preopened directory**: paths inside the guest mount work normally; paths
  outside it fail with the runtime's errno text. `tests/wasm/cases/filesystem_preopen.cp`
  pins the success path, run by `tests/wasm/run.sh` with
  `wasi-run.mjs --preopen=<host-dir>:/work`.

## Tests

- `tests/stdlib/filesystem_api_test.cp` — 126 checks covering existing and
  missing directories, empty directories, nested creation, listing and
  file/directory distinction, path joining/parents/extensions/absolute and
  relative paths, invalid paths, permission errors, binary files with NUL
  bytes, `File` lifecycle and copy/rename/remove, symlink copy/delete
  behaviour, metadata and root-removal refusal.
- `tests/wasm/cases/filesystem_capability.cp` and
  `tests/wasm/cases/filesystem_preopen.cp` — WASI capability denial and
  preopened-directory behaviour.
- `examples/stdlibs/example_012_filesystem.cp` — runnable tour of the API.
