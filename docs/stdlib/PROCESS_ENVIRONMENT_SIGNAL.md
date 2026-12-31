# C+ process, environment, pipe and signal APIs

Four C+ standard-library classes cover the process-facing POSIX surface:

- `Environment` (`stdlib/process.hp`) — read, change and remove process
  environment variables.
- `Process` (`stdlib/process.hp`) — start a child from an explicit argument
  vector, wait for it, observe its exit status, signal it.
- `Pipe` (`stdlib/process.hp`) — an unnamed pipe with owned descriptors.
- `Signal` (`stdlib/signal.hp`) — install, ignore, restore, block and raise
  process signals through `sigaction`.

They wrap the C library and POSIX system calls directly; no second process or
signal engine is added, and every fallible operation reports through the
existing `error` record instead of terminating the process.

```cpp
#include "stdlib/error.hp"
#include "stdlib/string.hp"
#include "stdlib/process.hp"
#include "stdlib/signal.hp"

error err = error();
Environment env = Environment();
string key = string("CPLUS_GREETING");
string value = string("hello");
env.set(&key, &value, &err);

Process child = Process("/bin/echo");
const char *args[1];
args[0] = "hello world";
child.set_arguments(1, args, &err);
child.start(&err);
child.wait(&err);
int status = child.exit_code();
```

## Platform support

| Platform | Environment | Process / Pipe | Signal |
| --- | --- | --- | --- |
| POSIX (Linux, macOS) | get/set/unset/contains | full implementation | full implementation |
| Windows, WASI | contains/get via `getenv`; set/unset report `CPLUS_EXIT_UNSUPPORTED` | same classes compile, every operation reports `CPLUS_EXIT_UNSUPPORTED` | same class compiles, every operation reports `CPLUS_EXIT_UNSUPPORTED` |

Platform-specific code is isolated behind `CPLUS_STDLIB_POSIX_PROCESS` and
`CPLUS_STDLIB_POSIX_SIGNAL`, so the surface builds everywhere even though only
POSIX runs it.

## `Environment`

C+ has no static class members, so `Environment` is a state-free handle: the
object stores no environment data, and every method reads or modifies the
process-global environment through `getenv` / `setenv` / `unsetenv`. Names and
values use the owning C+ `string` type.

| Method | Behaviour |
| --- | --- |
| `int contains(string *name)` | `1` when the variable is present (including an empty value); `0` otherwise or for a NULL name. |
| `int get(string *name, string *out, error *err)` | Copies the value into the caller-owned `string` `out` (the string is cleared first). An absent variable is an error with category `STDLIB_CATEGORY_RANGE`; allocation failure is `STDLIB_CATEGORY_MEMORY`. |
| `int set(string *name, string *value, error *err)` | Creates or overwrites the variable (`overwrite = 1`). An empty name or a name containing `=` is rejected with `STDLIB_CATEGORY_INVALID`. Failure of `setenv` is reported with `CPLUS_EXIT_IO` and the `strerror` text. |
| `int unset(string *name, error *err)` | Removes the variable. Unsetting an absent variable succeeds (POSIX `unsetenv`). |

`get` / `set` / `unset` return `STDLIB_FAIL` with the error record set on
failure and `STDLIB_OK` on success.

## `Process`

### Construction and configuration

- `Process(const char *executable)` copies the executable text; no process
  starts until `start()`. `is_valid()` reports whether the copy succeeded.
- `int set_arguments(int count, const char **arguments, error *err)` copies an
  argument vector. The array contains the program arguments **without**
  `argv[0]`: the executable is always `argv[0]`. NULL entries, a negative
  count, or a NULL array with a non-zero count are rejected. It cannot be
  called after `start()` (`STDLIB_CATEGORY_LIFECYCLE`).
- `int set_working_directory(const char *directory, error *err)` copies the
  path the child `chdir`s into before `exec`. NULL and empty paths are
  rejected; it cannot be called after `start()`. (This accepts the path text
  directly; the filesystem workstream's `Path` class is a separate API on
  `develop`.)

No shell is involved: arguments are passed verbatim to `execvp` (the
executable is looked up on `PATH` when it contains no `/`). There is no
string-concatenation API that would introduce shell injection, and a missing
executable is reported as a start error instead of a silent 127 exit.

### Lifecycle

| Method | Behaviour |
| --- | --- |
| `int start(error *err)` | Forks and execs the child. Success is confirmed over a close-on-exec error pipe, so a failed `execvp` or `chdir` is reported by `start()` itself (with the child reaped, no zombie). Can be called once per object. |
| `int wait(error *err)` | Blocks until the child exits and records its status. Interrupted waits (`EINTR`) are retried, never reported as failures. Waiting twice is a successful no-op. |
| `int wait_for(int timeout_ms, error *err)` | Bounded wait: `1` when the child has exited, `0` when the timeout expired while it is still running, `STDLIB_FAIL` on an error. |
| `int terminate(error *err)` | Sends `SIGTERM` to the child and returns; call `wait()` to reap it. |
| `int send_signal(int signal_number, error *err)` | Sends any signal number to the child. |
| `int is_running(void)` | Non-blocking liveness check using `waitpid(..., WNOHANG)`; reaps a child that already exited. |
| `int exit_code(void)` | Exit status `0..255` for a normal exit, `-1` while running or when killed by a signal. |
| `int termination_signal(void)` | Signal number that terminated the child, or `0`. |
| `void drop(void)` | Owned-resource cleanup, also run at scope exit. |

### Child ownership, termination and timeouts

- `Process` owns the child once `start()` succeeds. `drop()` releases every
  owned string and, when the child is still running, sends `SIGTERM`, waits up
  to about one second for it to exit, then escalates to `SIGKILL` and reaps
  it. No zombie or orphan is left behind by a `Process` that drops.
- `terminate()` signals only the direct child process. Descendants in a
  process group are not signalled, because the child is not placed in its own
  process group.
- `wait()` has no built-in timeout; use `wait_for(timeout_ms, ...)` when a
  bound is needed. `wait_for` polls at 1 ms granularity and measures elapsed
  time with `CLOCK_MONOTONIC`.
- A `Process` object is single-use: once started it cannot be started again.
- The child inherits the usual descriptor set. `Process` itself creates only a
  close-on-exec error pipe (invisible to the child after `exec`), but any
  descriptor the caller opened without `FD_CLOEXEC` is inherited by the child
  exactly as in `fork` + `exec`.
- After `fork` the child calls only async-signal-safe operations (`close`,
  `chdir`, `execvp`, `write`, `_exit`) before `exec`; all allocation happens in
  the parent before the fork.

### Error paths

- `start` on an invalid executable, on a second call, on a missing executable,
  or on a working directory that cannot be entered returns `STDLIB_FAIL` with
  the error record set.
- `wait`, `wait_for`, `terminate` and `send_signal` before `start()` fail with
  `STDLIB_CATEGORY_LIFECYCLE`; `wait_for` rejects a negative timeout with
  `STDLIB_CATEGORY_RANGE`.

## `Pipe`

An unnamed pipe with an owned read descriptor and an owned write descriptor.
Both descriptors are created with `FD_CLOEXEC`.

| Method | Behaviour |
| --- | --- |
| `int open(error *err)` | Creates the pipe. Calling it on an already-open `Pipe` fails with `STDLIB_CATEGORY_LIFECYCLE`. |
| `int read(char *buffer, size_t capacity, error *err)` | Reads up to `capacity` bytes; returns the byte count, `0` for end-of-file, or `STDLIB_FAIL` with the error set. `EINTR` is retried. A zero-capacity read returns `0` without touching the descriptor. |
| `int write(const char *data, size_t length, error *err)` | Writes every byte, retrying short writes and `EINTR`. A reader that closed its end is reported as a broken-pipe error (`EPIPE`), not a silent short write. |
| `int close_write(error *err)` | Closes the write end so the reader observes EOF; idempotent. |
| `int close_read(error *err)` | Closes the read end; idempotent. |
| `int close(error *err)` | Closes both ends; idempotent. |
| `int is_open(void)` | `1` while either end is open. |
| `void drop(void)` | Closes both ends best-effort. |

### Avoiding deadlocks and broken pipes

- A pipe buffer is finite: writing more than it holds blocks until a reader
  drains it. The safe pattern is one thread (or process) writing while another
  reads; the test suite exercises 200 000 bytes with a writer thread and a
  reader loop.
- Close the write end when done (`close_write`) so the reader's `read` returns
  `0` instead of blocking forever.
- Writing to a pipe whose read end is closed raises `SIGPIPE`, whose default
  action terminates the process *before* `write` can return `EPIPE`. Ignore
  `SIGPIPE` first with the `Signal` wrapper (or avoid closing the reader early)
  so the broken pipe is observed as a `Pipe::write` error.
- `read` after the read end is closed, and `write` after the write end is
  closed, fail with `STDLIB_CATEGORY_LIFECYCLE`; NULL buffers and zero lengths
  are validated explicitly.

## `Signal`

| Method | Behaviour |
| --- | --- |
| `Signal(int signal_number)` | Records the signal number; the value is validated by the system call on first use. |
| `int install(signal_handler handler, error *err)` | Installs `handler` with `sigaction(2)` (`sa_flags = 0`, no `SA_RESTART`) and remembers the previous disposition. Re-installing replaces the handler without losing the original saved disposition. |
| `int ignore(error *err)` | Installs `SIG_IGN` and remembers the previous disposition. |
| `int restore(error *err)` | Restores the disposition saved by the first `install`/`ignore`; idempotent. |
| `int block(error *err)` / `int unblock(error *err)` | Add/remove the signal in the calling thread's blocked mask with `sigprocmask`. |
| `int is_blocked(void)` | Whether the calling thread currently blocks the signal. |
| `int raise(error *err)` | Delivers the signal to the calling thread. |
| `int signal_number(void)` | The wrapped signal number. |
| `int is_installed(void)` | Whether a handler is currently installed. |
| `void drop(void)` | Restores the previous disposition (best effort). |

An invalid signal number, a NULL handler, or an uncatchable signal (`SIGKILL`,
`SIGSTOP`) makes the operation return `STDLIB_FAIL` with the error record set.
Because `sa_flags` is `0`, blocked system calls can return `EINTR`; the
`Process` and `Pipe` wrappers retry them.

### Restrictions inside a signal handler

A signal handler runs asynchronously in the interrupted thread. Only
**async-signal-safe** operations are permitted there: writing a
`volatile sig_atomic_t`, `write` to a raw descriptor, `_exit`, or an
async-signal-safe libc call. Ordinary C+ operations — allocating memory,
constructing or modifying `string`, using `error`, `println`/`printf`, `Pipe`,
`Process`, `Environment` — are **not** async-signal-safe and must never be
called from a handler. The test program's handler only assigns a
`volatile sig_atomic_t`.

Where a descriptor-level write is needed, the safe pattern is to store an
integer descriptor in a `volatile sig_atomic_t`-adjacent static and call
`write(2)` only.

## Tests

`tests/stdlib/process_test.cp` is self-checking (prints `PROCESS_TEST
checks=<n> failures=<n>` and exits non-zero on any failure). It covers:

- Environment: absent/present, set/overwrite, empty value, unset, get of an
  absent variable, invalid names, NULL arguments.
- Process: invalid executable, argument copying and validation, nonzero exit
  status (7), missing executable error, missing working directory error,
  working directory observed by `/bin/pwd`, `wait()` retrying through a
  `SIGALRM`-interrupted wait, `wait_for` timeout and completion, `terminate`
  (`SIGTERM`), `send_signal(SIGKILL)`, `drop()` on a running child.
- Pipe: open/double-open, write/read/EOF, close semantics, invalid arguments,
  broken pipe with `SIGPIPE` ignored, and a 200 000-byte concurrent transfer
  that would deadlock if only one side made progress.
- Signal: install/raise/restore, ignore, block/unblock, invalid signal
  numbers, uncatchable `SIGKILL`, NULL handler.

Run it with:

```sh
build/c+ tests/stdlib/process_test.cp -o build/stdlib-tests/process_test
build/stdlib-tests/process_test
```
