# StdLibs Examples (`stdlib/`)

Modern C+ zero-heap standard library examples (`print`/`println`/`scan`/`read_*`, CTL containers, `try`/`catch`, and deterministic RAII).

> No `#include "cplus/cplus.h"` is needed — `stdlib/` headers include the runtime automatically.

| File | Header(s) | What it covers |
|---|---|---|
| `example_001_print_scan.cp` | `stdlib/io.hp` | `print`, `println`, `scan`, `read_int`, `read_line` |
| `example_002_arrays.cp` | `stdlib/ctl/array.hp` | `array<T, N, stack>`, `.at()`, `.front()`, `.back()`, `println("{}", arr)` |
| `example_003_vectors.cp` | `stdlib/ctl/vector.hp` | `vector<T, data_stack>`, `.push()`, `.pop()`, `println("{}", vec)` |
| `example_004_strings.cp` | `stdlib/ctl/string.hp` | `string<arena>`, `.append()`, `.length()` |
| `example_005_deque_list.cp` | `stdlib/ctl/deque.hp`, `list.hp` | `deque<T, arena>` and `list<T, pool>` |
| `example_006_stack_queue.cp` | `stdlib/ctl/stack.hp`, `queue.hp` | `stack<T, data_stack>` and `queue<T, data_stack>` |
| `example_007_maps_sets.cp` | `stdlib/ctl/map.hp`, `set.hp` | `map`, `set`, `unordered_map` |
| `example_008_try_catch.cp` | `stdlib/ctl/array.hp` | `try` / `catch (Exception err)` on out-of-bounds `.at()` |
| `example_009_raii_scope.cp` | `stdlib/ctl/vector.hp`, `string.hp` | Deterministic scope-exit RAII cleanup |
| `example_010_text_io_files.cp` | `stdlib/io.hp`, `string.hp`, `file.hp` | `print`, `println`, `scan`, `read_int`, `read_line`, file read/write, `trim`, `remove`, `replace`, `split`, `strtol`/`strtod` |
| `example_011_language_tour.cp` | `stdlib/ctl/array.hp` | `class`, constructor, `this->`, `drop()`, `struct`, `enum`, `switch`, loops, `try`/`catch` |
| `example_012_filesystem.cp` | `stdlib/filesystem.hp`, `stdlib/file.hp` | `File` create/write/append/read/copy/rename/remove, `Directory` create_all/list_files/remove_all, `Path` filename/stem/extension/parent/join |

## Build & Run

```sh
c+ examples/stdlibs/example_003_vectors.cp -o /tmp/ex3 && /tmp/ex3
```
