# Modern C+ ports of the inspiration language sample workloads — proof pack

Upstream inspected via `gh api repos/aardappel/goose/contents/samples`: the
inspiration language programs and their expected-output files (`samples/expected/`).

**These are independent Modern C+ reimplementations of the sample workloads — no
inspiration language source was copied.** the inspiration language is Apache-2.0; this pack derives only the
subject matter (names and algorithmic goals) and uses this repository's own
helpers in `common.h`.

## Coverage (honest)

30 self-contained `.cp` programs compile with the repository C+ compiler in
default (Safe) mode and run deterministically: `tour, memory, strings, errors,
shapes, functions, sieve, sorting, sudoku, maze, huffman, linked_list, bst,
word_freq, records, life, ...` — includes two games/puzzles (`sudoku`, `maze`),
a game-of-life simulation (`life`) and an algorithmic pack.

The ports were originally plain C11. They now build in Modern C+ (default mode)
with explicit nullable annotations and masked truncating casts where C+
diagnostics require them. The two compiler issues the ports surfaced were fixed
in `compiler/Sema/CPlusRewriter.cpp` with regression tests:
file-scope array bounds must not be wrapped in a runtime check, and a
conversion suffix inside an arithmetic expression must close before the outer
arithmetic suffix.

## Proof

`sh examples/modern_c_ports/run.sh` → `PORTS_MODERN_C <cases> <pass> <fail>`;
the runner rebuilds every binary from source with `c+ --default --no-werror`
(so the default Safe-mode undefined sanitizer stays enabled), runs it under
`timeout 20`, and diffs stdout against `expected/`.

Non-claims: outputs are from the independent ports, **not** byte-for-byte
copies of the inspiration language's expected files; matching names do not imply semantic or
performance equivalence. No ABI/compiler changes; no inspiration language code vendored.
