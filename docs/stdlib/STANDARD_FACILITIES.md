# Standard facilities: UUID, configuration, file watching, memory-mapped files

This page documents four standard-library headers added for common application
needs, and records why the remaining candidates were not implemented.

All four headers are `static inline` (no exported symbol, no C ABI change), use
the existing `error` record for recoverable failures, expose no `cplus_`
prefix on any public name, and own their text through the C+ `string` type or
the checked stdlib allocator.

| Header | Facility | Platform |
| --- | --- | --- |
| `stdlib/uuid.hp` | RFC 9562 UUID values, parsing, formatting, v4/v7 generation | POSIX, WASI |
| `stdlib/configuration.hp` | INI-style configuration store with typed access and environment override | portable |
| `stdlib/file_watcher.hp` | File/directory change detection by stat-snapshot polling | POSIX, WASI (Windows reports unsupported) |
| `stdlib/memory_mapped_file.hp` | Read-only and read/write `mmap` views of a file | POSIX (WASI/Windows report unsupported) |

## UUID (`stdlib/uuid.hp`)

`class uuid` holds the 16 RFC 9562 bytes. The default constructor is the nil
UUID.

- `parse(text, err)` accepts the canonical 8-4-4-4-12 text in either hex case,
  with an optional pair of surrounding braces, and rejects every other form.
  A failed parse leaves the destination unchanged.
- `to_text(out, size, err)` writes 36 lowercase hex characters plus NUL;
  `size` must be at least `UUID_TEXT_SIZE` (37). `text()` returns the same
  value as an owned `string`.
- `to_bytes` / `from_bytes` expose the 16 raw bytes; `equals`, `is_nil`,
  `version`, `variant` and `timestamp_ms` (version 7 only, else -1) query a
  value; `copy_from` deep-copies one.
- `generate_random` (version 4) and `generate_time` (version 7) fill a UUID
  from the operating-system CSPRNG (`getentropy`, or `/dev/urandom` where
  `getentropy` is unavailable). Free wrappers `uuid_generate_random`,
  `uuid_generate_time` and `uuid_from_text` accept a destination pointer.

Security properties:

- No hash, cipher or PRNG is implemented in this header; random bits come
  from the host entropy source and the header keeps no state.
- A version 4 UUID has 122 random bits and is an *identifier*, not a secret:
  it is stored and transmitted in clear text and must not be used as a
  password or key.
- A version 7 UUID embeds the Unix millisecond timestamp in its first 48 bits,
  so it discloses creation time; use version 4 when that matters.
- Without an entropy source, generation fails with `CPLUS_EXIT_IO` and leaves
  the UUID nil; parsing and formatting still work. Define
  `UUID_NO_OS_RANDOM` before including the header to exercise that path.

Portability: POSIX (Linux, macOS, BSD) and WASI libc.

## Configuration (`stdlib/configuration.hp`)

`class configuration` is a case-sensitive key/value store with a deliberately
small INI syntax:

```
# a whole-line comment
[server]
host = localhost
port = 8080
banner = "  quoted value keeps spaces  "
log.level = info
```

- The first `=` on a line splits key and value; both are trimmed.
- Lines whose first non-blank character is `#` or `;` are comments. Inline
  comments do not exist: `key = a # b` stores `a # b` verbatim.
- `[section]` makes later keys `section.key`; a dotted section name `[a.b]`
  makes `a.b.key`.
- One pair of matching `"` or `'` around a value is removed.
- Keys must not contain spaces, `=`, `[` or `]`; section names must not
  contain spaces or those three characters.
- Duplicate keys keep the last value.
- A malformed line reports its line number and the whole load is rejected:
  `load_text` and `load_file` are failure-atomic.

Access:

- `get_text(key, fallback)` returns a borrowed pointer (valid until the next
  modification); `get_string(key, fallback, out, err)` copies into an owned
  `string`.
- `get_integer`, `get_number` and `get_boolean` return the fallback when the
  key is absent and `STDLIB_FAIL` with `CPLUS_EXIT_CONVERSION` when the value
  is present but malformed. Booleans accept `true/false`, `yes/no`, `on/off`
  and `1/0` case-insensitively.
- `set`, `remove_key`, `has_key`, `count`, `key_at`, `value_at`, `clear` and
  `drop` manage the store.
- `apply_environment(prefix, applied, err)` replaces values from
  `PREFIX_KEY_NAME`, where the key is upper-cased and every character outside
  `A-Z`, `0-9` becomes `_` (`query.timeout` under `APP` becomes
  `APP_QUERY_TIMEOUT`). An empty variable is ignored. `applied` receives the
  number of keys overridden.
- `load_file` reads a whole file up to `CONFIGURATION_FILE_LIMIT` (4 MiB by
  default); a larger file is refused with `CPLUS_EXIT_BOUNDS`, a missing or
  unreadable file reports `CPLUS_EXIT_IO`.

Values are data only: they are never evaluated, expanded or executed.

## FileWatcher (`stdlib/file_watcher.hp`)

`class file_watcher` watches one file or one directory (its direct children,
not recursive). `watch_path` takes the initial snapshot and queues nothing.

- `refresh(err)` compares the current state with the last snapshot and queues
  the differences; it returns how many changes this call added (0 for no
  change) or `STDLIB_FAIL`.
- Changes are queued as `FILE_WATCH_ADDED`, `FILE_WATCH_MODIFIED` or
  `FILE_WATCH_REMOVED` with the base name of the directory child (or of the
  watched file). `pending()` counts the queue, `next_change(kind, name,
  size, err)` pops one (`STDLIB_EOF` when empty, `STDLIB_FAIL` when the name
  does not fit the buffer), and `clear_changes` drops the queue.
- `active`, `watched_path` and `drop` expose and release the watch.

Limits and properties (deliberate, documented):

- Detection is polling, not an operating-system event queue: latency equals
  the caller's `refresh` period, and no kernel queue can overflow silently.
- A modification is an mtime or size change. Content that changes without
  changing size, with the timestamp forced back, is not detected; content is
  never hashed.
- Timestamps are compared at the file system's resolution.
- A directory entry that vanishes between `readdir` and `stat` is ignored.
- `mlock`, symlink targets, recursive directory trees and watch depth limits
  are not handled.

Portability: POSIX (Linux, macOS, BSD) and WASI libc with preopened
directories. On Windows `watch_path` reports `CPLUS_EXIT_UNSUPPORTED`.

## MemoryMappedFile (`stdlib/memory_mapped_file.hp`)

`class memory_mapped_file` maps a regular file with `mmap`.

- `open_readonly(path, err)` maps `PROT_READ` / `MAP_PRIVATE`;
  `open_readwrite(path, err)` maps `PROT_READ | PROT_WRITE` / `MAP_SHARED`.
  A missing file reports `CPLUS_EXIT_IO`, a non-regular file (such as a
  directory) `CPLUS_EXIT_UNSUPPORTED`, and opening a second file before
  `drop` reports `CPLUS_EXIT_OWNERSHIP`.
- `data()` returns the borrowed read-only view and `mutable_data()` the
  writable view (NULL for a read-only or empty mapping); `size()` is the
  mapped length; `is_open()` and `is_writable()` query state.
- `sync(err)` flushes a read/write mapping with `msync(MS_SYNC)`; a read-only
  or empty mapping succeeds without touching the file.
- `drop()` unmaps; calling it twice is inert. A failed open leaves the object
  unchanged.
- A zero-length file opens successfully with `size() == 0` and `data() ==
  NULL`.

Limits: the mapping is a snapshot of the file's extent. Truncating or
shrinking the file through another handle while it is mapped can deliver
`SIGBUS` on a later access; this header never resizes the file.

Portability: POSIX (Linux, macOS, BSD). WASI has no `mmap`; on WASI and
Windows `MEMORY_MAPPED_FILE_SUPPORTED` is 0 and every open reports
`CPLUS_EXIT_UNSUPPORTED`.

## Candidates evaluated and not implemented

| Candidate | Decision | Reason |
| --- | --- | --- |
| Cache | Skipped | No reusable caching contract is defined by the project yet (eviction policy, key comparison, thread safety and ownership would all need a specification). The containers already provide the building blocks; adding an LRU-shaped container now would be speculation rather than a needed facility. |
| Event | Skipped | Event dispatch already exists at the right layer (`async.hp` event loop, `thread.hp` primitives, callback patterns in `cli.hp`); a second event abstraction would duplicate libuv's loop and add ownership rules nothing in the repository needs. |
| Observer | Skipped | An observer registry needs a lifetime/threading contract for listener removal that the standard library does not have. It is a design pattern, not a facility with fixed semantics, and would not be exercised by existing code. |
| Archive | Skipped | Reading/writing archive formats (tar, zip) requires an established library; the repository vendors none, and hand-writing parsers is forbidden. Archive extraction also requires path-traversal and size-limit enforcement that belongs with the library chosen later. |
| Compression | Skipped | The repository links zstd only inside the packaged compiler artifact, not in the stdlib test matrix, so a wrapper header could not be built and tested by the standard suites; compressing without a vetted library is not acceptable. |
| Cryptographic hashing | Skipped | Never implement cryptographic primitives from scratch. The SHA-256/MD5/etc. surface needs a vetted implementation (OpenSSL/libcrypto, or a vendored audited source) with documented security properties and a test matrix; no such dependency is part of the default build. |
| Localization | Skipped | Locale-specific message formatting depends on the host C library's locale data and has no cross-platform contract on WASI; the `string` and `text` headers plus `printf` already cover text handling today. |
| SystemInformation | Skipped | Portability varies sharply per platform (WASI exposes almost nothing) and no consumer in the repository needs a normalized inventory; the existing `time.hp` / `fs.hp` helpers cover the queries used today. |

None of the skipped candidates was added without a demonstrated need, and each
would be reconsidered against a concrete consumer and a vetted dependency.
