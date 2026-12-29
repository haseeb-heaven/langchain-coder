# Function visibility: `private` and `internal`

C+ 0.4 adds two contextual specifiers to free-function declarations and
definitions:

- `private` — callable only from the file that contains the declaration.
- `internal` — callable only from files in the same directory (the module) as
  the declaration.

```c
/* stdlib/memory.hp */
#ifndef CPLUS_STD_MEMORY_HP
#define CPLUS_STD_MEMORY_HP
internal size_t stdlib_mem_capacity(const void *ptr) { /* ... */ }
#endif
```

A call outside the allowed scope is rejected by the C+ front end:

```text
tests/cases/app.cp:7:12: error: [CPLUS-VISIBILITY] function 'stdlib_mem_capacity'
is internal and cannot be called from 'tests/cases/app.cp'
  return stdlib_mem_capacity(p);
         ^~~~~~~~~~~~~~~~~~~
help: declared 'internal' at stdlib/memory.hp:74:1; an internal function may
only be called from files in 'stdlib'
```

The specifier is compiler metadata. It is stripped during lowering, so it adds
no field, no symbol and no ABI change: the generated C declaration and
`sizeof`/`alignof` are unchanged, and `static`/`extern` keep their C meaning.

## Syntax and scope

The specifier may appear before a file-scope function definition or prototype,
either leading or among existing declaration specifiers:

```c
private int helper(int x) { return x + 1; }
private static inline int helper2(int x) { return x + 2; }
internal int shared_helper(int x);
```

`private` and `internal` are contextual: they are recognised only in
`.cp`/`.hp` sources and only in a file-scope function declarator. In
`.c`/`.h` sources and in expressions they remain ordinary identifiers, and a
name that is a macro name or typedef name in that source is an ordinary
identifier too (so `#define internal static` and `typedef int private;` work
unchanged). Existing C code keeps compiling and keeps its linkage.

Calls inside the declaring file are always allowed for both specifiers.
`internal` additionally allows files whose directory equals the declaring
file's directory; path `.` and `..` segments are normalised before comparing.

## How the check works

The C+ rewriter lexes the source before Clang sees it. When a `.hp` header is
lowered (TU-4), each visibility declaration is registered with its declaring
file, line and column. Every including translation unit is then checked at each
direct call site whose name matches a registered declaration. Macros that
expand to such a call (defined in the TU or in a lowered `.hp` header) are
followed through their replacement tokens, so a macro use site is rejected as
the call it expands to, provided the macro is defined before the use. The check
runs at compile time in every TU independently of separate compilation, so a
call from another translation unit is rejected when that unit is compiled.

Diagnostics carry the `[CPLUS-VISIBILITY]` code, the call site's file, line and
column, and a `help:` line with the private/internal declaration's location
and the rule that failed.

## Limits

Visibility is a C+ front-end call-site rule, not link-time hiding. It does not
check:

- calls through a function pointer or any indirect call;
- calls from raw C sources or from a translation unit that does not include the
  declaration through a `.hp` header;
- class members: `private:` and `public:` labels inside a class body are still
  accepted and unenforced (CLS-7);
- symbol visibility in the produced object file; a `static` function keeps
  its C linkage rules and a non-`static` one remains an ordinary symbol.

A `private` declaration in a header is callable only from that header, not from
a separate implementation `.cp` file. Put the declaration and its callers in
one file, or use `internal` when files in the same directory are the intended
callers.

## Tests

- `tests/visibility/run_tests.sh` — positive, negative and cross-TU cases,
  including separate compilation and a plain-C identifier control.
- `tests/spec_conformance/sections/s02-translation-units/` — VIS-1..VIS-4
  conformance cases.
