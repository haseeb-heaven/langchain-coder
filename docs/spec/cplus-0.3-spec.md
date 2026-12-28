# C+ Language Specification

**Version 0.3.3 · status: normative for the shipped implementation, alpha quality**

This document defines the C+ language: which programs a conforming C+ compiler
must accept, which it must reject, and what the accepted programs must do. It is
written against the shipped implementation of `c+` 0.3.3-alpha and cites the
source location and the test that enforce each normative claim. Anything the
implementation does not do is stated as *not implemented* (§17), never as a
guarantee.

- **Specification version:** 0.3.3 (`0.3.x` series), matching `kLanguageVersion`
  in [compiler/LangFeatures.h:67](../../compiler/LangFeatures.h#L67).
- **Conformance suite:** [tests/spec_conformance](../../tests/spec_conformance/README.md),
  one directory per section of this document.
- **Scope of a normative claim:** every `MUST`/`MUST NOT`/`SHOULD` statement
  carries a bracketed requirement id (for example `BND-3`) and the enforcement
  that makes it observable — a diagnostic code, a compiler source location, or a
  conformance case. A claim whose enforcement cell reads *not enforced* is not a
  guarantee and is repeated in §17.
- **Change control:** the specification follows the implementation. A claim is
  added only after the implementation demonstrates it; where the two disagree
  the implementation wins and the disagreement is recorded in §18 with the issue
  number that tracks it.

## 1. Scope, terms and conformance

### 1.1 What C+ is

C+ is C17 with a small, closed set of additions: deterministic destruction of
resource types, lightweight classes with methods, managed heap allocation,
explicit ownership transfer, contextual nullability and bounds diagnostics, and
a checked runtime. It is not a new parser or code generator: the compiler lowers
the C+ surface to plain C and hands that C to the host Clang driver, which
performs preprocessing, type checking, optimization and code generation
([compiler/Sema/CPlusRewriter.cpp:1-18](../../compiler/Sema/CPlusRewriter.cpp#L1),
[CMakeLists.txt:18-27](../../CMakeLists.txt#L18)).

**GEN-1.** A C+ implementation MUST NOT change the meaning of a valid C17
program that uses none of the syntax in §3.4, except where the program violates
a rule in §4–§10, which is then reported by the diagnostics in §15.
*Enforcement:* `tests/spec_conformance/sections/s02-translation-units/pass/tu_plain_c.c`,
`tests/spec_conformance/sections/s02-translation-units/pass/tu_plain_cp.cp`;
whole C17 corpus in `tests/cases/` and `tests/native/`.

**GEN-2.** The memory layout of standard C objects MUST be unchanged:
`sizeof`/`alignof` of scalar types, pointers and standard structs are exactly
those of the host C ABI; `T *` remains one pointer. C+ metadata lives out of band
(compiler analysis, side tables, `/*cplus$own:…*/` annotations in the lowered
text), never in the object representation.
*Enforcement:* `tests/spec_conformance/sections/s02-translation-units/pass/tu_abi_layout.c`,
`tests/cplus_stl/run_abi_compat.sh`, [docs/abi/STRICT_C_ABI_BOUNDARY.md](../abi/STRICT_C_ABI_BOUNDARY.md).

### 1.2 Conformance terms

**GEN-3.** The words MUST, MUST NOT, SHOULD, SHOULD NOT and MAY are used in the
sense of RFC 2119. A *conforming program* is one this document accepts; a
*conforming implementation* accepts the programs this document accepts and
rejects, with the diagnostic this document names, the programs it rejects.

**GEN-4.** ISO C17 semantics are inherited by reference and not restated. Where
this document is silent, the behaviour — including undefined behaviour — is
whatever ISO/IEC 9899:2018 and the host implementation give. "Defined by C+" is
never claimed for a construct that only ISO C defines.

**GEN-5.** A C+ implementation that reports `C+ <version>` at `-–version` claims
conformance to the specification of the same version. The conformance suite in
`tests/spec_conformance/` is versioned with the document and is the machine
checkable statement of that claim.

### 1.3 What a clean check does not mean

**GEN-6.** C+ analysis is static and deliberately incomplete. A program that
produces no diagnostic MUST NOT be read as *proven memory safe* or *free of
undefined behaviour*; §17 lists the classes of defect that pass today. The
guarantees that do hold are the ones attached to a specific rule and a specific
test in this document.

### 1.4 Document structure

| Section | Prefix | Covers |
| --- | --- | --- |
| 2 | `TU` | translation units, file extensions, preprocessing, `.hp` headers |
| 3 | `DEC` | declarations, types, expressions, contextual keywords |
| 4 | `RES` | resource types and deterministic destruction |
| 5 | `CTL` | scope exit, `defer`, `return`, `break`/`continue`, `goto` |
| 6 | `OWN` | ownership, move, borrowing, lifetime, aliasing |
| 7 | `EXC` | exceptions and cleanup |
| 8 | `NULL` | nullability |
| 9 | `BND` | bounds, including one-past pointer formation |
| 10 | `ARI` | checked arithmetic and integer conversions |
| 11 | `CLS` | classes, methods, constructors, templates |
| 12 | `LIB` | CTL and standard-library integration |
| 13 | `FFI` | the safe C+ / unsafe C boundary |
| 14 | `TGT` | native and WebAssembly targets |
| 15 | `DIA` | diagnostics, modes and the warning policy |
| 16 | `CMP` | C compatibility and feature-gate policy |
| 17 | `NIM` | not implemented, not guaranteed |
| 18 | `DIV` | known divergences between this document and the implementation |

## 2. Translation units, files and preprocessing

### 2.1 Translation unit

**TU-1.** A translation unit is one C17 translation unit whose source has been
lowered by the C+ rewriter. The rewriter copies every byte it does not
recognise, so diagnostics about ordinary C are the host compiler's diagnostics at
the original source positions
([compiler/Sema/CPlusRewriter.cpp:14-16](../../compiler/Sema/CPlusRewriter.cpp#L14)).

**TU-2.** Source files MAY use the extensions `.cp` (C+ source) and `.hp` (C+
header). `.c` and `.h` remain supported and are treated identically, except that
the obvious-null diagnostic is restricted to `.cp`/`.hp` sources
([compiler/Driver/Driver.cpp:60-67](../../compiler/Driver/Driver.cpp#L60),
usage text in [compiler/Main.cpp:77-81](../../compiler/Main.cpp#L77)).

*Enforcement:* `s02-translation-units/pass/tu_plain_c.c` (`.c`),
`pass/tu_plain_cp.cp` (`.cp`).

### 2.2 Preprocessing

**TU-3.** Preprocessing is performed by the host C compiler, not by C+. C+
analysis therefore sees the source after `#include "….hp"` expansion; ordinary
`#include <…>`, macros and conditionals keep their ISO C meaning
([compiler/Driver/Driver.cpp:2060-2120](../../compiler/Driver/Driver.cpp#L2060)).

**TU-4.** A `.hp` header named in `#include "<name>.hp"` MUST be lexed and
lowered as C+ source before the including unit is analysed, and its class and
resource declarations MUST be registered so that method calls, constructor sugar
and destructor naming resolve in the including unit
([compiler/Sema/CPlusRewriter.h:14-25](../../compiler/Sema/CPlusRewriter.h#L14),
[compiler/Driver/Driver.cpp:954-1000](../../compiler/Driver/Driver.cpp#L954)).

*Enforcement:* `s02-translation-units/pass/tu_hp_class.cp` with `tu_class_helper.hp`.

**TU-5.** `.hp` headers are resolved from, in order: the directory of the
including file, the current directory, `$CPLUS_INCLUDE` (except in STRICT), the
shipped C+ include directory, the C+ SDK root, the C+ source root
([compiler/Driver/Driver.cpp:743-770](../../compiler/Driver/Driver.cpp#L743)).
A `.hp` include that cannot be resolved MUST be rejected with
`cannot find C+ header '<name>'`
([compiler/Driver/Driver.cpp:957-961](../../compiler/Driver/Driver.cpp#L957)).

*Enforcement:* `s02-translation-units/fail/tu_missing_hp_include.cp` expects
`cannot find C+ header`.

**TU-6.** In `--strict` mode `$CPLUS_INCLUDE` and the source-root search MUST be
ignored for `.hp` resolution, so that environment variables cannot inject
unanalysed C+ code into a strict build (issue #202)
([compiler/Driver/Driver.cpp:753-766](../../compiler/Driver/Driver.cpp#L753)).

*Enforcement:* not covered by an executable case; the rule is a path-hardening
property of the driver (see §17).

### 2.3 Translation-unit boundaries

**TU-7.** Each translation unit is analysed on its own. C+ state (live owners,
bounds knowledge, class and resource registries) is not carried across
translation units; declarations become known to a unit only through a `.hp`
include, which registers classes, constructors and destructor symbols for it
([compiler/Sema/CPlusRewriter.h:14-25](../../compiler/Sema/CPlusRewriter.h#L14)).
A resource type known only through a separately compiled object is unknown to the
C+ pass and receives no automatic destruction (§17).

*Enforcement:* `s02-translation-units/pass/tu_hp_class.cp` and
`pass/tu_cross_unit_owner.cp` (a header-declared resource is destroyed in the
including unit).

### 2.4 Function visibility

**VIS-1.** A free function declaration or definition at file scope MAY be
prefixed by the contextual specifier `private`. The specifier is compiler
metadata: it is stripped when the source is lowered and changes neither the C
function type, the C declaration nor any object layout or ABI. A call to a
`private` function MUST be rejected unless the call appears in the same file as
the declaration, with
`[CPLUS-VISIBILITY] function '<name>' is private and cannot be called from
'<file>'` and a `help:` line naming the declaration's file, line and column
([compiler/Sema/CPlusRewriter.cpp:3779](../../compiler/Sema/CPlusRewriter.cpp#L3779)).

*Enforcement:* `s02-translation-units/pass/vis_public.cp`,
`s02-translation-units/fail/vis_private_call.cp`,
`tests/visibility/run_tests.sh` (positive, negative and cross-TU cases).

**VIS-2.** The contextual specifier `internal` uses the same syntax and lowering
and restricts calls to files in the directory of the declaring file (the
module). A call from another directory MUST be rejected with
`[CPLUS-VISIBILITY] function '<name>' is internal and cannot be called from
'<file>'` and the same declaration location in `help:`.

*Enforcement:* `s02-translation-units/pass/vis_internal_same_dir.cp`,
`s02-translation-units/fail/vis_internal_other_dir.cp`.

**VIS-3.** A declaration in a `.hp` header is registered when the header is
lowered (TU-4), so the VIS-1/VIS-2 scope check runs in every translation unit
that includes it, including separately compiled translation units. Enforcement
does not rely on a naming convention, a comment, link-time symbol hiding or an
undocumented header.

*Enforcement:* `tests/visibility/run_tests.sh` cross-TU cases
(`cross_tu/app/main_fail_private.cp`, `main_fail_internal.cp`, and the
separately compiled positive link/run case).

**VIS-4.** C compatibility is preserved: visibility specifiers are recognised
only in `.cp`/`.hp` sources and only in file-scope function declarations. In
`.c`/`.h` sources, everywhere an expression is expected, and whenever the word
is a macro name (`#define internal static`) or a typedef name
(`typedef int private; private f(void);`), `private` and `internal` remain
ordinary identifiers. The specifiers do not change linkage (`static`/`extern`
keep their C meaning) or `sizeof`/`alignof`.

*Enforcement:* `s02-translation-units/pass/vis_plain_c_identifier.c`,
`tests/visibility/cases/legacy_identifier.c`, `plain_c_macro.c`,
`plain_c_typedef.c`, `cplus_shadowed_specifiers.cp`.

**VIS-5.** Visibility is a C+ front-end call-site check, not link-time hiding.
It does not cover: calls made through a function pointer or other indirect
call; calls from raw C code or from a translation unit that does not see the
declaration through a `.hp` include; or class members (the `public:`/`private:`
labels of CLS-7 remain unenforced). A `private` declaration in a header is
callable only from that header, not from a separate implementation `.cp` file;
use `internal` when implementation files in the same directory must call it.

*Enforcement:* limits are documented, not claimed as guarantees (§17).

## 3. Declarations, types and expressions

C+ adds no new types. Every type is a C17 type; the additions below are
declaration and expression forms that lower to plain C.

### 3.1 Contextual keywords

**DEC-1.** The C+ surface is spelled with these words, which the rewriter treats
as C+ syntax only in the positions this document defines: `resource`, `class`,
`owned`, `managed`, `defer`, `self`, `nullptr`, and `template`/`typename` for
templates (the keyword names are collected in
[compiler/LangFeatures.h:50-62](../../compiler/LangFeatures.h#L50)). Allocation
and transfer are ordinary *functions* whose names the checks recognise:
`cplus_new`, `cplus_new_array`, `cplus_alloc`, `cplus_zalloc`, `cplus_release`
and `cplus_move` (§4, §6, §12). A program SHOULD NOT use the words above as
ordinary identifiers: outside their C+ positions they are copied through
unchanged, so such a use is valid C but leaves the C+ reading ambiguous.
Treating them as reserved is the safe convention.

**DEC-2.** `nullptr` is a null pointer constant. It lowers to `((void *)0)`, so
a C+ source needs no `<stddef.h>` for null
([compiler/Sema/CPlusLexer.h:31-38](../../compiler/Sema/CPlusLexer.h#L31)).
`NULL` is an ordinary identifier and is never rewritten.

*Enforcement:* `s03-declarations/pass/dec_nullptr.cp`; the diagnostic form is in §8.

### 3.2 Type inference and `auto`

**DEC-3.** `auto name = init;` declares `name` with the type of `init`. The
rewriter emits `__typeof__(init) name = init;`, which is not evaluated twice
([compiler/Sema/CPlusRewriter.cpp:3082-3112](../../compiler/Sema/CPlusRewriter.cpp#L3082)).
`auto` MAY appear in a `for` clause. `auto` is *not* general type inference
(there is no `auto` parameter or return type lowering beyond templates, §11).

*Enforcement:* `s03-declarations/pass/dec_auto.cp`,
`pass/dec_auto_for.cp`.

### 3.3 `for`-range

**DEC-4.** `for (decl : expr) body` iterates a fixed-size array (element count
known at compile time) or a C+ managed allocation (`managed T *p`, whose length
is recorded, §6). The loop variable is a copy of the element. Each iteration is
a scope of its own for destruction purposes (§4, §5)
([compiler/Sema/CPlusRewriter.cpp:2539-2650](../../compiler/Sema/CPlusRewriter.cpp#L2539)).

*Enforcement:* `s03-declarations/pass/dec_range_for.cp`,
`s05-control-flow/pass/ctl_range_for_drop.cp`.

### 3.4 Default arguments

**DEC-5.** A trailing function parameter MAY have a default argument
(`int f(int a, int b = 2)`); defaults trail, so a defaulted parameter followed by
one without a default is rejected by the C front end. Defaults are applied at C+
call sites in the same translation unit. A call that omits a parameter which has
no default is rejected with `no default argument for parameter <n> in call to
'<f>'` rather than reaching the C compiler's arity check
([compiler/Sema/CPlusRewriter.cpp:1510-1730](../../compiler/Sema/CPlusRewriter.cpp#L1510)).

*Enforcement:* `s03-declarations/pass/dec_default_arg.cp`,
`fail/dec_default_arg_missing` expects `no default argument for parameter 1`.

### 3.5 Declaration in an `if` condition

**DEC-6.** `if (decl; cond)` declares `decl` in a scope covering the `if`, its
`else` and its body
([compiler/Sema/CPlusRewriter.cpp:3169-3215](../../compiler/Sema/CPlusRewriter.cpp#L3169)).

*Enforcement:* `s03-declarations/pass/dec_if_decl.cp`.

### 3.6 `.len`

**DEC-7.** `.len` is a property, not a method call, and is defined only for a
fixed-size array (folded to its element count) and for a C+ managed allocation
(element count recorded by the allocator; §6). For a fixed-size allocation the
value folds at compile time and may be used in a constant expression
([compiler/Sema/CPlusRewriter.cpp:1447-1475](../../compiler/Sema/CPlusRewriter.cpp#L1447),
[:3302-3346](../../compiler/Sema/CPlusRewriter.cpp#L3302)).

**DEC-8.** `.len` without parentheses on any other object is not a C+
construct; it is left to the C front end and reported as an ordinary member error
(`no member named 'len'`). `.len()` as a *call* on an object that is neither an
array nor a managed allocation is rejected by the rewriter with `'len()' cannot
be called on '<name>'; use the .len property on a static array or C+ managed
allocation` ([compiler/Sema/CPlusRewriter.cpp:3369](../../compiler/Sema/CPlusRewriter.cpp#L3369)).

*Enforcement:* `s03-declarations/pass/dec_len_static.cp`,
`fail/dec_len_call_on_object.err`.

### 3.7 Statements not added

**DEC-9.** C+ does not define new statement forms beyond `defer` (§5), `throw`
and `try`/`catch` (§7), and the class/template declarations of §11. A C17
statement keeps its C17 meaning.

## 4. Resource types and deterministic destruction

### 4.1 Declaration

**RES-1.** `resource struct T { … };` declares a struct whose values are *owned*:
each live value in automatic storage is destroyed exactly once, deterministically,
when its scope ends. The keyword only annotates ownership; the struct has exactly
the layout of the same struct without `resource`
([compiler/Sema/CPlusRewriter.cpp:338-348](../../compiler/Sema/CPlusRewriter.cpp#L338),
[compiler/Sema/RaiiLowering.h:1-20](../../compiler/Sema/RaiiLowering.h#L1)).

**RES-2.** The destructor of `T` is the function `void T_drop(T *self)`
([compiler/Sema/TypeChecker.cpp:62](../../compiler/Sema/TypeChecker.cpp#L62)).
For a `class` the destructor may be written as the member `void drop(void)`
(§11). A resource type with no destructor is a defect: the implementation lowers
the call to an undeclared `T_drop` instead of reporting a C+ diagnostic (§18,
issue tabled in §17).

*Enforcement:* `s04-resources/pass/res_auto_drop.cp`,
`pass/res_class_drop_method.cp`.

### 4.2 When destruction runs

**RES-3.** Live resource values of a scope are destroyed when the scope exits —
at the closing brace, at `return`, at `break`/`continue` that leave the scope,
and once per loop iteration for a declaration inside the loop body. Destruction
is in reverse declaration order within a scope, and inner scopes before outer
ones ([compiler/Sema/RaiiLowering.cpp:1780-1990](../../compiler/Sema/RaiiLowering.cpp#L1780)).

*Enforcement:* `s04-resources/pass/res_two_owners_reverse_order.cp`,
`pass/res_drop_on_return.cp`, `pass/res_drop_per_iteration.cp`,
`pass/res_nested_scopes.cp`.

### 4.3 Copying and transfer

**RES-4.** A live resource value MUST NOT be copied implicitly. `T b = a;` on
live `a` is rejected with `resource 'b' cannot be copied from 'a'` and the help
`transfer ownership with cplus_move(a)`
([compiler/Sema/AstSafetyCheck.cpp:5000-5100](../../compiler/Sema/AstSafetyCheck.cpp#L5000)).

*Enforcement:* `s04-resources/fail/res_implicit_copy.err`.

**RES-5.** Ownership is transferred with `cplus_move(a)`, which yields a value
the destination owns and leaves `a` in a moved-from (zeroed) state that MUST NOT
be used (§6).

*Enforcement:* `s06-ownership/pass/own_move_once.cp`.

### 4.4 Explicit destruction

**RES-6.** Calling the destructor explicitly (`T_drop(&x)`) discharges the
automatic obligation for `x`: the scope exit performs no second destruction when
the explicit call provably dominates it, and a guarded drop-state flag is
emitted when it does not (`if (c) T_drop(&x);` still destroys exactly once on
both paths). Destroys in mutually exclusive arms of an `if`/`else`, `switch`
case, or a branch that returns before the join count as one destruction per
path, not as a second destruction of the same object
([compiler/Sema/RaiiLowering.cpp](../../compiler/Sema/RaiiLowering.cpp)).

*Enforcement:* `s04-resources/pass/res_explicit_drop_once.cp`,
`pass/res_explicit_drop_conditional.cp`,
`pass/res_explicit_drop_both_branches.cp`,
`pass/res_explicit_drop_reinit_again.cp`.

**RES-7.** A resource value in automatic storage is destroyed even when its
destructor runs on a zeroed value; a conforming destructor SHOULD therefore
tolerate the moved-from state. A second *explicit* destructor call on the same
still-destroyed object is diagnosed with
`resource '<name>' is explicitly dropped more than once` (a warning in the
default safe mode, an error in `--strict`). Use, move, borrow, field access or
return of a destroyed binding is diagnosed (`use of destroyed resource`,
`move of destroyed resource`, `borrow of destroyed resource`,
`return of destroyed resource`) until the binding is validly re-initialised by
an assignment, an address passed to a re-init call, or a member call; the
re-initialisation re-arms the automatic destruction.

*Enforcement:* `s04-resources/fail/res_second_explicit_drop.cp`,
`fail/res_move_after_drop.cp`, `fail/res_borrow_after_drop.cp`,
`pass/res_explicit_drop_reinit_again.cp`.

### 4.5 Aggregates

**RES-8.** An array of resource elements has no automatic element cleanup. The
implementation reports `array of resource type '<T>' has no automatic element
cleanup` with the help `drop each element explicitly, or use a managed
allocation`; under the default warning policy that warning is fatal (§15), so
such an array is a compile-time rejection by default and is permitted only with
`--no-werror`
([compiler/Sema/RaiiLowering.cpp:1877-1890](../../compiler/Sema/RaiiLowering.cpp#L1877)).

*Enforcement:* `s04-resources/fail/res_array_of_resources.err`.

**RES-9.** A resource value MAY be returned by value from a function and MAY be
initialised with a brace initializer (`owned Res r = {10};`); the destination
value is the owner and the temporary has no separate obligation.

*Enforcement:* `s04-resources/pass/res_return_by_value.cp`.

## 5. Scope exit, control flow and `defer`

### 5.1 `defer`

**CTL-1.** `defer <statement>;` runs `<statement>` when the enclosing scope
exits, before the automatic destruction of that scope's resource values
([compiler/Sema/RaiiLowering.cpp:500-660](../../compiler/Sema/RaiiLowering.cpp#L500)).

*Enforcement:* `s05-control-flow/pass/ctl_defer_before_drop.cp`.

**CTL-2.** Several `defer` statements in one scope run in reverse order (last
deferred runs first), and a `defer` inside a loop body belongs to that
iteration, so it runs on every iteration
([compiler/Sema/RaiiLowering.cpp:983-1010](../../compiler/Sema/RaiiLowering.cpp#L983)).

*Enforcement:* `s05-control-flow/pass/ctl_defer_lifo.cp`,
`pass/ctl_defer_per_iteration.cp`.

**CTL-3.** A `defer` runs on every path out of its scope, including `return`,
`break` and `continue`; the deferred statement observes the scope's final state.

*Enforcement:* `s05-control-flow/pass/ctl_defer_return.cp`.

**CTL-4.** A `defer` operand may be a single statement or a braced block. A
`return`, `break`, `continue` or `goto` inside a deferred statement is rejected
with `'<keyword>' cannot jump out of a defer cleanup`
([compiler/Sema/RaiiLowering.cpp:598-620](../../compiler/Sema/RaiiLowering.cpp#L598)).

*Enforcement:* `s05-control-flow/fail/ctl_defer_jump_out.cp`.

**CTL-5.** A braced `defer { … }` block is one deferred region: its statements
run once, in source order, when the scope exits (issue #339 fixed the earlier
behaviour where the block ran immediately as well).

*Enforcement:* `s05-control-flow/pass/ctl_defer_block_once.cp`,
`fail/ctl_defer_requires_statement.cp`.

### 5.2 Non-local exits

**CTL-6.** `goto` and `throw` that skip the destruction of a live resource are
diagnosed with `'goto' bypasses C+ cleanup; destructors may not run` and
`'throw' bypasses C+ cleanup; destructors may not run`. `setjmp`/`longjmp` are
diagnosed separately with `'setjmp' bypasses C+ deterministic cleanup`
(`[CPLUS-FFI]`) and `'longjmp' bypasses C+ deterministic cleanup`
(`[CPLUS-RAII]`). All of these are warnings in the default mode and errors in
`--strict`; under the default warning policy a warning is fatal (§15), so the
construct is rejected by default as well
([compiler/Sema/RaiiLowering.cpp:1180-1300](../../compiler/Sema/RaiiLowering.cpp#L1180),
strict/`warning` selection at
[:676-689](../../compiler/Sema/RaiiLowering.cpp#L676)).

A `goto` that leaves a scope with live owners also emits their destructor calls
at the jump site (issue #183), so the warning is about the unsupported jump
construct rather than a skipped destructor.

*Enforcement:* `s05-control-flow/fail/ctl_goto_skips_owner.cp` (default mode
rejects because the warning is fatal), `pass/ctl_goto_skips_owner_no_werror.cp`
with `--no-werror` (compiles; the owner is destroyed before the jump).

**CTL-7.** An indirect call whose target cannot be seen is a STRICT finding: a
warning in the default mode, an error in `--strict`
([compiler/Sema/RaiiLowering.cpp:1310-1325](../../compiler/Sema/RaiiLowering.cpp#L1310)).

*Enforcement:* `s05-control-flow/fail/ctl_longjmp_skips_owner.cp` (rejected in
the default mode because the `[CPLUS-RAII]` warning is fatal).

**CTL-8.** Ordinary `return`, `break` and `continue` always destroy the owners
they leave behind; they are never "non-local" in this sense (§4, RES-3).

## 6. Ownership, move, borrowing, lifetime and aliasing

### 6.1 What C+ tracks

**OWN-1.** C+ tracks exactly three kinds of value: resource values (§4),
`managed` allocations, and the borrows formed by taking the address of a tracked
value or passing it to a function. Everything else is plain C and is outside the
ownership model (§17).

### 6.2 Move

**OWN-2.** `cplus_move(a)` transfers ownership from `a` to the destination
expression. The destination becomes the owner; `a` is left zeroed and is still
destroyed at scope exit, so a conforming destructor MUST tolerate the
moved-from state
([compiler/Sema/CPlusRewriter.cpp:1632](../../compiler/Sema/CPlusRewriter.cpp#L1632),
[compiler/Sema/AstSafetyCheck.cpp:8116](../../compiler/Sema/AstSafetyCheck.cpp#L8116)).

*Enforcement:* `s06-ownership/pass/own_move_once.cp`.

**OWN-3.** A second `cplus_move` of the same binding is diagnosed as
`resource '<a>' is moved more than once`, and reading a moved-from binding as
`use of moved-from resource '<a>'` — an error in `--strict`
(`use-after-move: use of moved-from resource '<a>'`), a warning otherwise. Both
are fatal under the default warning policy (§15); the program compiles only
with `--no-werror`, and a conforming program MUST treat a moved-from binding as
dead ([compiler/Sema/AstSafetyCheck.cpp:8100-8135](../../compiler/Sema/AstSafetyCheck.cpp#L8100)).

*Enforcement:* `s06-ownership/fail/own_double_move.cp`,
`fail/own_use_after_move.cp`.

**OWN-4.** `owned T x = init;` states explicitly that `x` owns its value. The
keyword requires a resource type: `'owned' requires a resource type, but '<T>'
is not a resource`
([compiler/Sema/CPlusRewriter.cpp:2263](../../compiler/Sema/CPlusRewriter.cpp#L2263)).

*Enforcement:* `s06-ownership/pass/own_owned_declaration.cp`,
`fail/own_owned_non_resource.cp`.

### 6.3 Managed allocation

**OWN-5.** `managed T *p = cplus_new(T);` (and `cplus_new_array(T, n)`,
`cplus_alloc`, `cplus_zalloc`, and the arrays they produce) allocate tracked heap
storage that the binding owns; it is released at scope exit without an explicit
`cplus_release`. `p.len` is the element count (§3, DEC-7).

*Enforcement:* `s06-ownership/pass/own_managed_scope.cp`.

**OWN-6.** A double release is rejected: `[CPLUS-OWNER] double free of '<p>'`.
A use of a released pointer is rejected with
`[CPLUS-LIFETIME] [CPLUS-SAFE-LIFETIME] use-after-free: dereference of released
pointer '<p>'` (an aliased case reports `possible use-after-free` against the
alias)
([compiler/Sema/StaticBoundsCheck.cpp:348-362](../../compiler/Sema/StaticBoundsCheck.cpp#L348),
[compiler/Sema/AstSafetyCheck.cpp:9190-9230](../../compiler/Sema/AstSafetyCheck.cpp#L9190)).

*Enforcement:* `s06-ownership/fail/own_double_release.cp`,
`fail/own_use_after_release.cp`.

**OWN-7.** `p = realloc(p, …)` — reallocating into the binding that is its own
source — is rejected (`[CPLUS-REALLOC]`, with `[CPLUS-ALIAS]` where the saved
alias is the problem), because a failed reallocation loses the original block.

*Enforcement:* `s06-ownership/fail/own_realloc_self.cp`.

### 6.4 Borrowing

**OWN-8.** Taking the address of a tracked value, or passing a tracked value's
address to a function, forms a *borrow* for the lifetime of that access. Using
the borrow after the owner was destroyed is rejected: `borrow '<x>' of '<r>' is
used after that resource was destroyed`
([compiler/Sema/AstSafetyCheck.cpp:8937](../../compiler/Sema/AstSafetyCheck.cpp#L8937)).

*Enforcement:* `s06-ownership/fail/own_borrow_after_destroy.cp`,
`pass/own_borrow_use.cp`.

**OWN-9.** There is no explicit borrow operator. `LangFeatures.h` names a
`borrow`/`cplus_borrow` spelling but no such keyword or function exists in
0.3.3, and a call to it is an ordinary undeclared-function error (§17).

*Enforcement:* `s06-ownership/unsupported/own_borrow_operator.cp`.

### 6.5 What is not enforced

**OWN-10.** C+ does not implement a Rust-style borrow checker: there are no
lexical lifetimes, no exclusivity rule between aliases, and no temporal
guarantee for raw C pointers that C+ did not allocate. Aliasing diagnostics
cover the tracked cases only; §17 lists the specific classes that pass. This is
a statement about the specification, not a guarantee.

## 7. Exceptions and cleanup

C+ exceptions are an ABI-neutral setjmp/longjmp mechanism, not C++ exceptions:
there are no unwind tables, no destructors run during propagation, and the
pointer representation is untouched
([runtime/include/cplus/cplus.h:846-880](../../runtime/include/cplus/cplus.h#L846)).

**EXC-1.** `throw <int-expression>;` raises an exception;
`try { … } catch (Exception e) { … }` handles it. The handler's `e` is an
`Exception` value with `code`, `message`, `file` and `line` fields.

*Enforcement:* `s07-exceptions/pass/exc_throw_catch.cp`.

**EXC-2.** A `try` statement MUST have exactly one `catch` clause. A second
clause is rejected: `multiple catch clauses are not supported: C+ has a single
Exception type; only the first handler runs`
([compiler/Sema/CPlusRewriter.cpp:8484](../../compiler/Sema/CPlusRewriter.cpp#L8484)).

*Enforcement:* `s07-exceptions/fail/exc_second_catch.cp`.

**EXC-3.** A `throw` that leaves a scope with a live resource owner is rejected:
`'throw' bypasses C+ cleanup; destructors may not run` with the help `release
live owners before throwing, or declare the owner outside the try region`.
The same rejection applies, in SAFE and STRICT mode, to a direct call to a
same-TU throwing helper (including a helper that reaches `throw` transitively).
A function-pointer call with an unresolved target or a call to an `extern`
function whose body is in another translation unit is rejected in `--strict`
(DEFAULT stays permissive for those unverifiable calls, matching issue #47).
C+ has no exception-driven destruction — `throw` is lowered to a
setjmp/longjmp jump and never runs destructors — so a program MUST destroy
owners before throwing
([compiler/Sema/RaiiLowering.cpp](../../compiler/Sema/RaiiLowering.cpp)).

*Enforcement:* `s07-exceptions/fail/exc_throw_past_owner.cp`,
`fail/exc_extern_call_past_owner.cp`,
`fail/exc_fnptr_call_past_owner.cp`.

**EXC-4.** Nested `try` and rethrow are supported: a `throw` inside a `catch`
clause propagates to the next enclosing handler. Owners declared inside a catch
handler are destroyed on every early exit from that handler (`return`, `break`,
`continue`); a `goto` or rethrow past a live catch-local owner is diagnosed by
EXC-3.

*Enforcement:* `s07-exceptions/pass/exc_nested_rethrow.cp`,
`pass/exc_catch_early_exit.cp`.

**EXC-5.** With `--auto-runtime`, a runtime safety violation raised while a try
frame is live becomes a catchable exception carrying the violation's exit code;
without a handler it stays fatal
([compiler/Main.cpp:244-254](../../compiler/Main.cpp#L244),
`cplus_set_auto_runtime` in
[runtime/include/cplus/cplus.h:895-900](../../runtime/include/cplus/cplus.h#L895)).

*Enforcement:* `s07-exceptions/pass/exc_auto_runtime.cp` (a bounds violation
caught with code 101), and `s09-bounds/runtrap/bnd_runtime_oob.cp` for the fatal
case.

**EXC-6.** The catch parameter type MUST be `Exception`. Any other type is
rejected: `[CPLUS-EXC] catch parameter type must be 'Exception': C+ has a single
exception type` (issue #337).

*Enforcement:* `s07-exceptions/fail/exc_wrong_handler_type.cp`.

## 8. Nullability

**NULL-1.** In modern C+ sources (`.cp`/`.hp`) a raw pointer is *non-nullable*
by construction: assigning an exact null constant (`NULL`, or an integer literal
`0`, including a cast of one) to a pointer-typed binding, returning one from a
function that returns a pointer, or passing one to a pointer parameter is
rejected with `[CPLUS-NONNULL] null constant assigned to non-nullable pointer
'<p>'` (or `… returned from non-nullable pointer function '<f>'`,
`… passed to non-nullable pointer parameter`)
([compiler/Sema/NonNullCheck.cpp:300-370](../../compiler/Sema/NonNullCheck.cpp#L300)).

*Enforcement:* `s08-nullability/fail/nul_null_assign.cp`,
`fail/nul_null_arg.cp`, `fail/nul_null_return.cp`.

**NULL-2.** This is a token-level syntax check, not a type system
([compiler/Sema/NonNullCheck.cpp:1-8](../../compiler/Sema/NonNullCheck.cpp#L1)).
`nullptr` is treated as an exact null constant like `NULL` and `0` (it lowers
to `((void *)0)`): `int *p = nullptr;` is rejected in direct declarations,
returns, arguments and `cplus_nonnull` member initializers unless the pointer
is marked `CPLUS_NULLABLE`. Null-valued object-like macros defined in the same
translation unit and parenthesized `(0)` are also recognised.

*Enforcement:* `s08-nullability/pass/nul_nullptr_is_null.cp`,
`tests/compiler/nonnull/neg_nullptr_*.cp`.

**NULL-3.** `CPLUS_NULLABLE` (or `cplus_nullable`) before a pointer declaration
marks it nullable and suppresses the null-constant check; both spellings are
defined as empty macros in
[runtime/include/cplus/cplus.h:23-28](../../runtime/include/cplus/cplus.h#L23),
so a source that uses the mark MUST include that header.

*Enforcement:* `s08-nullability/pass/nul_nullable_mark.cp`.

**NULL-4.** Dereferencing a pointer that the analysis can prove null is
rejected: `[CPLUS-LIFETIME] [CPLUS-SAFE-LIFETIME] null pointer dereference`.

*Enforcement:* `s08-nullability/fail/nul_deref_null.cp`.

**NULL-5.** The `[CPLUS-NONNULL]` check runs only on `.cp`/`.hp` sources
([compiler/Driver/Driver.cpp:60-67](../../compiler/Driver/Driver.cpp#L60)); the
same program named `.c` compiles. NULL-4's analysis message applies to both.

*Enforcement:* `s08-nullability/pass/nul_c_source_not_checked.c`.

**NULL-6.** Nullability is not flow-sensitive in general: a pointer whose value
depends on a call result, a parameter or arithmetic is not tracked, and a
guarded dereference is accepted without the checker proving the guard. §17.

## 9. Bounds semantics

**BND-1.** Every subscript of a fixed-size array is checked when the index is
statically determinable. A constant index outside `0 .. N-1` is rejected:
`[CPLUS-BOUNDS] constant array index <i> is outside the bounds of '<a>'`, with a
second `[CPLUS-SAFE-BOUNDS]` diagnostic at the same site
([compiler/Sema/StaticBoundsCheck.cpp:340-400](../../compiler/Sema/StaticBoundsCheck.cpp#L340)).

*Enforcement:* `s09-bounds/fail/bnd_constant_oob.cp`,
`fail/bnd_multidim_oob.cp` (per-dimension extents are tracked, including
`g[i / 4][i % 4]` ranges over a 4×4 object).

**BND-2.** When the index cannot be proven in range, the compiler inserts a
runtime check `__cplus_bounds_check(index, length, name)`
([compiler/Sema/CPlusRewriter.cpp:7170](../../compiler/Sema/CPlusRewriter.cpp#L7170),
[runtime/include/cplus/cplus.h:293](../../runtime/include/cplus/cplus.h#L293)).
A violation terminates the program with exit code 134 and
`C+ error: index <i> is outside the bounds of '<a>' (length <n>)` on stderr — a
trap, not undefined behaviour.

*Enforcement:* `s09-bounds/runtrap/bnd_runtime_oob.cp`,
`pass/bnd_runtime_in_range.cp`.

**BND-3.** A pointer one past the end of a fixed-size array MAY be formed and
compared (`int *end = a + 4;`) and is a valid loop bound.

*Enforcement:* `s09-bounds/pass/bnd_one_past_form.cp`.

**BND-4.** Dereferencing the one-past pointer, or forming a pointer further
outside the array, is rejected as a bounds violation.

*Enforcement:* `s09-bounds/fail/bnd_one_past_deref.cp`.

**BND-5.** `--legacy-c` disables the bounds diagnostics entirely: the same
out-of-range constant subscript compiles. Code compiled that way is not bounded
(§15, §17).

*Enforcement:* `s15-diagnostics-modes/pass/dia_legacy_disables_bounds.cp`.

**BND-6.** Bounds knowledge is per-translation-unit and per-object: a subscript
through a pointer whose extent is unknown is not checked statically. Dynamic
array indices on managed allocations are checked against the recorded element
count only when the compiler can attach the `.len` (§6, DEC-7).

**BND-7.** Nothing here is a memory-safety proof: the checks cover the array
objects the analysis can see, and a pointer laundered through an integer or
another translation unit escapes them (§17).

## 10. Checked arithmetic and integer conversions

**ARI-1.** C+ does not change C integer semantics. Implicit conversions,
narrowing conversions and the usual arithmetic conversions behave exactly as in
C17 and are not diagnosed; a program that relies on them keeps its C meaning
(§1, GEN-1).

*Enforcement:* `s10-arithmetic/pass/ari_narrowing_unchanged.cp`.

**ARI-2.** An expression the analysis can fold to a signed overflow is
diagnosed with `[CPLUS-ARITH] signed integer overflow in <addition|subtraction|
multiplication>` (or `signed integer overflow of a compile-time constant`), and
a division or remainder by zero with `[CPLUS-ARITH] division by zero`. Both are
warnings that are fatal under the default warning policy and errors in `--strict`
([compiler/Sema/AstSafetyCheck.cpp:9180-9240](../../compiler/Sema/AstSafetyCheck.cpp#L9180),
[:6410-6500](../../compiler/Sema/AstSafetyCheck.cpp#L6410)).

*Enforcement:* `s10-arithmetic/fail/ari_div_zero.cp`.

**ARI-3.** The host compiler's own overflow diagnostics on a constant expression
(`overflow in expression; result is … with type 'int'`) are surfaced and
categorised as `[CPLUS-FFI]`, not silently dropped
([compiler/Sema/AstSafetyCheck.cpp:9690-9715](../../compiler/Sema/AstSafetyCheck.cpp#L9690)).

*Enforcement:* `s10-arithmetic/fail/ari_const_overflow.cp`.

**ARI-4.** A heap allocation whose element count times element size wraps
`size_t` is rejected: `[CPLUS-OWNER] allocation size wraps size_t; check the
multiplication before allocating`
([compiler/Sema/StaticBoundsCheck.cpp:6140](../../compiler/Sema/StaticBoundsCheck.cpp#L6140),
[compiler/Sema/AstSafetyCheck.cpp:8471](../../compiler/Sema/AstSafetyCheck.cpp#L8471)).

*Enforcement:* `s10-arithmetic/fail/ari_alloc_wrap.cp`.

**ARI-5.** Checked arithmetic is a *library* feature, not a language feature:
`stdlib/advanced_types.hp` provides `int32_add_checked`, `int32_sub_checked`,
`int32_mul_checked` and the `uint32/64`, `int64` equivalents, each returning 1 on
success and 0 on overflow, implemented with `__builtin_*_overflow`
([stdlib/advanced_types.hp:72-120](../../stdlib/advanced_types.hp#L72)).

*Enforcement:* `s10-arithmetic/pass/ari_checked_helpers.cp`.

**ARI-6.** Safe mode instruments runtime integer arithmetic the analysis cannot
prove safe before lowering to the backend:
signed `+`, `-`, `*`, `+=`, `-=`, `*=`, `++`, `--`, unary `-` and nested
expressions trap at runtime through `__cplus_checked_*_i64` when the result
overflows the operand width; `/` and `%` trap on a zero divisor and on
`signed MIN / -1`; shifts trap on a negative or out-of-range count and on a
signed left shift reaching the sign bit; out-of-range narrowing and
float-to-int conversions trap; allocation extents trap on a `size_t` overflow
in the count-by-size multiplication and in an additive offset argument
(`__cplus_checked_size_mul` / `__cplus_checked_size_add`). A trap prints a
`C+ runtime error` and exits with status 110 (arithmetic) or 111 (conversion).
Unsigned addition, subtraction and multiplication keep C17 wrapping semantics
and are not trapped; unsigned division/remainder by zero and invalid shift
counts are trapped. `--legacy-c` inserts none of these checks and keeps plain C
behaviour ([compiler/Sema/CPlusRewriter.cpp:7430](../../compiler/Sema/CPlusRewriter.cpp#L7430),
[compiler/Sema/AstSafetyCheck.cpp:2065](../../compiler/Sema/AstSafetyCheck.cpp#L2065)).

*Enforcement:* `tests/compiler/arithmetic/run_suite.py` (22 runtime trap and
positive cases, plus `--legacy-c` no-instrumentation control).

## 11. Classes, methods, constructors and templates

**CLS-1.** `class T { fields; methods; };` declares a struct whose methods lower
to free functions `T_<method>(T *self, <params>)`; a method call `obj.m(args)`
or `ptr->m(args)` lowers to `T_m(&obj, args)` / `T_m(ptr, args)`
([compiler/Sema/CPlusRewriter.cpp:1-12](../../compiler/Sema/CPlusRewriter.cpp#L1),
[:3347](../../compiler/Sema/CPlusRewriter.cpp#L3347)). The receiver inside a
method body is `self` and `this`, both spelling the same pointer.

*Enforcement:* `s11-classes-templates/pass/cls_methods_this.cp`,
`pass/cls_methods_self.cp`.

**CLS-2.** Fields keep their declaration order and their C layout; methods are
not stored in the object, so `sizeof(T)` is the size of the fields
([tests/cases/class_template_box.cp](../../tests/cases/class_template_box.cp)
pins the layout).

*Enforcement:* `s11-classes-templates/pass/cls_layout.cp`.

**CLS-3.** A constructor is written `T(<params>) { … }` and invoked with the
constructor-call sugar `T x = T(args);` or `T x;`. `= default` is accepted and
`= delete` suppresses the constructor. An in-class field initializer
(`int width = 5;`) is applied to every construction path, including classes that
also declare a constructor (issue #336 fixed the earlier drop).

*Enforcement:* `s11-classes-templates/pass/cls_constructor.cp`,
`pass/cls_deleted_constructor.cp`, `pass/cls_field_init_with_ctor.cp`.

**CLS-4.** A method may be declared in the class and defined out of line as
`ret T::m(params) { … }`, including the constructor form `T::T(params)`.

*Enforcement:* `s11-classes-templates/pass/cls_out_of_line.cp`.

**CLS-5.** A class or struct template is declared with
`template <typename T> struct Box { … };` and instantiated per type argument;
each instantiation is monomorphised to one plain C struct and the instantiated
layout is the layout of the fields as written. Function templates
(`template <typename T> T add(T a, T b)`) are supported the same way
([compiler/Sema/StlTemplateLowering.cpp](../../compiler/Sema/StlTemplateLowering.cpp)).

*Enforcement:* `s11-classes-templates/pass/cls_template_box.cp`,
`pass/cls_function_template.cp`.

**CLS-6.** Explicit and partial specialisation are **not** supported: they are
rejected with `explicit template specialisation is not supported`
([compiler/Sema/StlTemplateLowering.cpp:1976](../../compiler/Sema/StlTemplateLowering.cpp#L1976)).

*Enforcement:* `s11-classes-templates/fail/cls_template_specialisation.cp`.

**CLS-7.** Access specifiers (`public:`, `private:`, `protected:` inside a
class body) are accepted and carry no access control: after lowering, every
field and method is a plain C struct member and a C function. Function-level
visibility (`private`/`internal` on free-function declarations) is a separate
rule, §2 VIS-1–VIS-5. Inheritance (`class D : public B`) and `virtual` are
rejected by the C front end (`unknown type name 'class'` / `'virtual'`) and
are not part of C+ (§17).

*Enforcement:* `s11-classes-templates/fail/cls_inheritance.cp`,
`fail/cls_virtual.cp`.

## 12. CTL and standard-library integration

**LIB-1.** Library classes are imported with `.hp` headers, which are lowered as
C+ source and registered for the including unit (§2, TU-4). Angle-bracket
headers such as `<cplus/cplus.h>` are ordinary C headers: they provide the
runtime helpers and macros, not class sugar.

*Enforcement:* `s12-ctl-stdlib/pass/lib_vector.cp`.

**LIB-2.** The CTL containers are used through their `.hp` header and their
class spelling, e.g.
`#include "stdlib/vector.hp"` with `vector v = vector(); v.push_back(3);
v.size(); v.at(0)`, and `#include "stdlib/ctl/map.hp"` with
`map<string<arena>, int, data_stack> m; m.insert(key, value); m.at(key)`
([stdlib/vector.hp:1-8](../../stdlib/vector.hp#L1),
[stdlib/cplus_stl/map.hp](../../stdlib/cplus_stl/map.hp)).

*Enforcement:* `s12-ctl-stdlib/pass/lib_vector.cp`,
`pass/lib_map_string_key.cp`, `pass/lib_string.cp`.

**LIB-3.** The library layer keeps the C ABI: every symbol it exports is a plain
C function or a macro, so including a library header never changes the layout of
a C object (§1, GEN-2).

*Enforcement:* `s02-translation-units/pass/tu_abi_layout.c`,
`tests/cplus_stl/run_abi_compat.sh`.

**LIB-4.** `print`, `println`, `print_fmt`, `println_fmt`, `scan` and `getline`
are macros from `cplus/cplus.h`, not language syntax. `print`/`println` are
format-free: each argument is dispatched on its type, and the items are printed
in order. `print_fmt` substitutes each `{}` with the next value. `scan` reads
values into the named objects (no address-of) and refuses an unsupported type
with a static assertion instead of a run-time surprise
([runtime/include/cplus/cplus.h:766-830](../../runtime/include/cplus/cplus.h#L766)).

*Enforcement:* `s12-ctl-stdlib/pass/lib_print.cp`,
`pass/lib_print_fmt.cp`, `pass/lib_scan.cp`.

**LIB-5.** The fixed-width aliases `int8/16/32/64`, `uint8/16/32/64` and the
checked helpers of ARI-5 come from `stdlib/advanced_types.hp`; they are typedefs
of `<stdint.h>` types, so their sizes are the C ones (§1, GEN-2).

*Enforcement:* `s12-ctl-stdlib/pass/lib_advanced_types.cp`.

**LIB-6.** The library is not a guarantee of safety by itself: a `vector` still
has unchecked paths, and §17 records which containers expose only checked
access. The conformance suite tests the API surface this document names, not
every function the tree exports.

## 13. FFI and the safe/unsafe boundary

**FFI-1.** Calling an ordinary C function from C+ code is allowed and is not
gated by an annotation: 0.3.3 has no working trust marker (`cplus_trusted` is
declared in `LangFeatures.h` and reported by the C compiler as an unknown
attribute, §17).

*Enforcement:* `s13-ffi-boundary/pass/ffi_c_call.cp`,
`unsupported/ffi_trusted_attribute.cp`.

**FFI-2.** Diagnostics that belong to the call boundary are surfaced rather than
dropped. The host compiler's format, precision, "will always overflow", overflow
and division-by-zero warnings on a call are reported as `[CPLUS-FFI]` (or
`[CPLUS-ARITH]` for the arithmetic ones), fatal under the default warning policy
and errors in `--strict`
([compiler/Sema/AstSafetyCheck.cpp:9690-9715](../../compiler/Sema/AstSafetyCheck.cpp#L9690)).

*Enforcement:* `s13-ffi-boundary/fail/ffi_format_mismatch.cp`.

**FFI-3.** `setjmp` is a cleanup boundary: it is reported as
`[CPLUS-FFI] 'setjmp' bypasses C+ deterministic cleanup` when a live owner would
survive it (§5, CTL-6).

*Enforcement:* `s05-control-flow/fail/ctl_longjmp_skips_owner.cp`.

**FFI-4.** In `--strict`, a pointer-taking function declared in a header whose
contract does not state what it does with the pointer is rejected with
`[CPLUS-FFI] function '<f>' has an environment-supplied contract with no
free/write/ownership-transfer effect … STRICT check cannot verify its effects`
([compiler/Sema/AstSafetyCheck.cpp:9768](../../compiler/Sema/AstSafetyCheck.cpp#L9768)).
No minimal reproducer for this path was found while writing the suite, so it is
recorded as an implementation detail and **not** claimed as a rule here (§17).

**FFI-5.** The boundary is where the guarantees stop. A pointer handed to C code
that C+ cannot analyse (a callback, a function pointer, an opaque library) is
outside the ownership model: no automatic destruction, no lifetime check, no
borrow check crosses it (§6 OWN-1, §17). Code built with `--legacy-c` is not
C+ code at all: every C+ analysis is off, and `LangFeatures.h` documents that
mode as "NOT considered safe"
([compiler/LangFeatures.h:33-40](../../compiler/LangFeatures.h#L33)).

## 14. Targets: native and WebAssembly

**TGT-1.** `c+` selects its target through the driver. The default target is
the host (`native`): it lowers C+ to C, invokes the host C compiler
(`findClangBinary`, overridable with `CPLUS_CLANG` except in `--strict`), and
then links
([compiler/Driver/Driver.cpp:370-430](../../compiler/Driver/Driver.cpp#L370)).

*Enforcement:* `s14-targets/pass/tgt_host_native.cp`.

**TGT-2.** `--target=wasm32-wasi` selects a first-class WASI preview1 target
built from the pinned `sysroot.tar` and wasm runtime objects shared with the
browser pipeline; `--print-targets` and `--print-target-capabilities=<target>`
report targets and their capabilities. Any other target name is rejected with
`unsupported target` rather than passed to the backend. See
[docs/WEBASSEMBLY.md](../WEBASSEMBLY.md) §6; the previously recorded absence
in `s14-targets/policy.md` is superseded and the CLI conformance evidence lives
in `tests/wasm/run.sh`.

*Enforcement:* `tests/wasm/run.sh` (conformance, negative target/sanitizer
configuration, reproducible builds).

**TGT-3.** Target-dependent behaviour follows the selected target triple:
`sizeof`, `alignof` and pointer width come from its compiler (`arm64` vs
`wasm32`), and C+ adds no fat pointer, tag bit or calling-convention change on
any target (§1, GEN-2;
[docs/abi/STRICT_C_ABI_BOUNDARY.md](../abi/STRICT_C_ABI_BOUNDARY.md)). The
shared source lowering and the safety AST keep C+ objects layout-compatible
with the target's C ABI.

**TGT-4.** Safety claims for `wasm32-wasi` are limited to what
`tests/wasm/run.sh` demonstrates: C+ lowering and Clang AST/ownership analysis
run before target lowering, STRICT remains fail-closed, and dynamic bounds and
checked-arithmetic runtime checks trap the module. The sanitizer runtime is not
available on the target and an explicit `--sanitize=` is rejected; threads and
`--auto-runtime` are unsupported and rejected. WASI host permissions are a host
policy, not a compiler guarantee. §17 (NIM-10) lists the residual limits.

## 15. Diagnostics, modes and the warning policy

### 15.1 Modes

**DIA-1.** `c+` has three analysis modes
([compiler/Main.cpp:164-183](../../compiler/Main.cpp#L164),
[compiler/Driver/Driver.cpp:1826-1832](../../compiler/Driver/Driver.cpp#L1826)):

| Mode | Flag | Meaning |
| --- | --- | --- |
| Safe (default) | — | C+ analysis runs; the checks of §4–§13 are applied |
| STRICT | `--strict` | fail-closed: the findings listed as STRICT become errors, and path/flag hardening is enabled |
| Legacy C | `--legacy-c` | no C+ analysis at all; ISO C behaviour, **not safe** |

**DIA-2.** In Safe mode a warning is an error by default: the compiler exits
non-zero with `error: <n> C+ warning(s) treated as errors (default warning
policy)`. `--no-werror` downgrades warnings to a successful compile, and the
resulting program keeps the diagnosable defect. In `--strict`, `--no-werror`
does not downgrade the STRICT findings: they remain errors
([compiler/Main.cpp:255-258](../../compiler/Main.cpp#L255)).

*Enforcement:* `s05-control-flow/fail/ctl_goto_skips_owner.cp` (default rejects),
`pass/ctl_goto_skips_owner_no_werror.cp` (`--no-werror` compiles),
`s15-diagnostics-modes/fail/dia_strict_keeps_goto_error.cp` with `--strict
--no-werror`.

**DIA-3.** `--legacy-c --strict` is a contradiction and is disclosed with a
`[CPLUS-LEGACY]` note instead of a silent clean check
([compiler/Driver/Driver.cpp:2165-2190](../../compiler/Driver/Driver.cpp#L2165)).

*Enforcement:* `s15-diagnostics-modes/pass/dia_legacy_strict_note.cp`.

**DIA-4.** Bounds diagnostics are disabled by `--legacy-c` (§9, BND-5).

*Enforcement:* `s15-diagnostics-modes/pass/dia_legacy_disables_bounds.cp`.

### 15.2 Stable diagnostic categories

**DIA-5.** The stable part of a C+ diagnostic is the bracketed code prefix
`[CPLUS-<CATEGORY>]`; the prose after it MAY change between releases. A tool that
needs to act on a diagnostic MUST match the code, not the message. The codes the
conformance suite observes, with what produces them:

| Code | Produced by | Severity | Case |
| --- | --- | --- | --- |
| `CPLUS-BOUNDS` | constant subscript outside an array extent; dereference of the one-past pointer | error | `s09-bounds/fail/*` |
| `CPLUS-SAFE-BOUNDS` | companion tag on the same bounds diagnostic | error | `s09-bounds/fail/bnd_constant_oob.cp` |
| `CPLUS-LIFETIME` | provable null dereference; use-after-free of a released pointer; borrow used after the owner was destroyed | error | `s06-ownership/fail/own_use_after_release.cp`, `s08-nullability/fail/nul_deref_null.cp` |
| `CPLUS-SAFE-LIFETIME` | companion tag on the same lifetime diagnostic | error | as above |
| `CPLUS-OWNER` | double release; allocation extent that wraps `size_t` | error | `s06-ownership/fail/own_double_release.cp`, `s10-arithmetic/fail/ari_alloc_wrap.cp` |
| `CPLUS-ALIAS` | alias of a reallocated object | error | `s06-ownership/fail/own_realloc_self.cp` |
| `CPLUS-REALLOC` | reallocating into the binding that is its own source | error | `s06-ownership/fail/own_realloc_self.cp` |
| `CPLUS-NONNULL` | null constant assigned to, returned from, or passed as a non-nullable pointer | error | `s08-nullability/fail/*` |
| `CPLUS-EXC` | a `catch` clause whose parameter type is not `Exception` | error | `s07-exceptions/fail/exc_wrong_handler_type.cp` |
| `CPLUS-RAII` | `longjmp` across a live owner; array of resource type | warning (fatal by default) | `s05-control-flow/fail/ctl_longjmp_skips_owner.cp`, `s04-resources/fail/res_array_of_resources.cp` |
| `CPLUS-ARITH` | signed overflow; division by zero | warning (error in STRICT) | `s10-arithmetic/fail/*` |
| `CPLUS-FFI` | `setjmp` across a live owner; format/field-width/precision/overflow diagnostics on a call | warning (error in STRICT) | `s13-ffi-boundary/fail/ffi_format_mismatch.cp` |
| `CPLUS-MULTITU` | note: STRICT analysis is per translation unit (stderr, not asserted by the suite) | note | — |
| `CPLUS-LEGACY` | note: STRICT has no effect with `--legacy-c` | note | `s15-diagnostics-modes/pass/dia_legacy_strict_note.cp` |

The tree also emits `CPLUS-BORROW`, `CPLUS-UNINIT`, `CPLUS-RACE`,
`CPLUS-VIEW`, `CPLUS-VARIANT`, `CPLUS-CFG`, `CPLUS-OPT`, `CPLUS-CONV`,
`CPLUS-FREE`, `CPLUS-SAFE-FREE`, `CPLUS-SAFE-ALLOC`, `CPLUS-SPATIAL`,
`CPLUS-SAFECC`, `CPLUS-LIBC`, `CPLUS-SUGGEST-SAFE-S`, `CPLUS-SAFE-CRT`,
`CPLUS-MULTITU`, `CPLUS-ANALYSIS` and `CPLUS-LEGACY` from their own analyses;
those paths are **not** exercised by this suite, so this document makes no
statement about when they fire beyond their presence in the source.

**DIA-6.** Exit status is part of the contract: `0` when the program was
accepted (or built and run successfully), non-zero when a diagnostic is fatal.
A `check` that reports a fatal diagnostic exits `1`; a checked runtime violation
traps with `134` (§9, BND-2).

**DIA-7.** `--diagnostics-format=json` emits one JSON record on stdout with
`schema: "cplus.diagnostics/1"`, the command, the input, `status`, `exit_code`
and a `diagnostics` array whose entries carry `severity`, `code`, `message`,
`file`, `line`, `column`, `help` and `origin`
([compiler/Main.cpp:371-389](../../compiler/Main.cpp#L371)).

*Enforcement:* `s15-diagnostics-modes/fail/dia_json_format.cp`.

**DIA-8.** A translation unit whose safety AST cannot be built is rejected in
STRICT mode (`[CPLUS-ANALYSIS] cannot build the C+ safety AST for this
translation unit; STRICT would silently skip all safety analysis`) rather than
analysed as if clean. This was observed once during this work and could not be
reproduced, so it is recorded as intended fail-closed behaviour, not as a
conformance case (§17).

## 16. Compatibility and feature-gate policy

**CMP-1.** The compatibility baseline is ISO C17. C+ adopts the C23/C2Y spelling
where the committee has one: `nullptr` (C23), `defer` and a declaration in an
`if` condition (C2Y, exercised by `tests/cases/c2y_defer.cp` and
`tests/cases/c2y_ifdecl.cp`). Extensions that exist only in C+ are the resource,
ownership, class and template rules of §4–§11.

**CMP-2.** C++-style syntax is accepted only where §11 defines its meaning:
`class`, methods with `self`/`this`, constructors, out-of-line `T::m`, `=
default` / `= delete`, access specifiers as no-ops, and
`template <typename T>`. C++ features with no C+ meaning are rejected by the C
front end rather than reinterpreted:

| Construct | Result |
| --- | --- |
| `class D : public B`, `virtual` | rejected: `unknown type name 'class'` / `'virtual'` |
| `namespace`, `ns::f` | rejected: `unknown type name 'namespace'` |
| reference parameters `int &r` | rejected by the C parser |
| `new` / `delete` | rejected: `use of undeclared identifier 'new'` |
| `~T()` destructor | rejected: `a constructor cannot declare a return type` (§18) |
| explicit/partial template specialisation | rejected with a C+ diagnostic (§11, CLS-6) |

**CMP-3.** Feature-gate policy: a construct that is experimental or only
partially implemented MUST NOT be silently treated as stable. It is either
rejected with a diagnostic, or listed in §17 with its status and tracking issue,
and the conformance suite carries a case that records its behaviour (pass, fail
or unsupported). Adding a construct to the language requires, in this order: a
normative rule in this document, a regression test in `tests/`, and a
conformance case here. Removing a MUST requires a version bump of §1, GEN-5.

**CMP-4.** The specification version and the compiler version are the same
string (`kLanguageVersion`, [compiler/LangFeatures.h:67](../../compiler/LangFeatures.h#L67));
`c+ --version` prints it. A `0.3.x` spec revision describes a `0.3.x` compiler.

## 17. Not implemented / not guaranteed

This section is the honest complement of §4–§13: the constructs and properties a
reader might reasonably expect from a language with these rules, that C+ 0.3.3
does **not** provide.

**NIM-1.** No Rust-style borrow checker: no lexical lifetimes, no exclusivity
between aliases, no borrow of a field, and no guarantee that a raw pointer C+
did not allocate is valid. The borrow diagnostics of §6 cover tracked owners
only.

**NIM-2.** No general temporal safety: use-after-free is diagnosed for pointers
C+ tracked (allocations it can see freed in the same translation unit). A
pointer laundered through an integer, a union, a cast, or another translation
unit escapes the analysis.

**NIM-3.** No cross-translation-unit ownership: a resource type known only
through a separately compiled object receives no automatic destruction (§2,
TU-7).

**NIM-4.** No inheritance, virtual dispatch, class-member access control,
reflection, operator overloading, namespaces, references, or `new`/`delete`
(§11, §16). Free-function visibility is limited to the call-site rule VIS-1–VIS-5
(§2); it is not link-time hiding.

**NIM-5.** No working trust annotation: `cplus_trusted` is declared in
`LangFeatures.h` but has no effect; the C compiler reports it as an unknown
attribute (`tests/spec_conformance/sections/s13-ffi-boundary/unsupported/ffi_trusted_attribute.cp`).

**NIM-6.** No `borrow` operator: `LangFeatures.h` names a `borrow` keyword, but
`cplus_borrow` is not defined and a call to it is an undeclared-function error
(`tests/spec_conformance/sections/s06-ownership/unsupported/own_borrow_operator.cp`).

**NIM-8.** No checked instrumentation for unsigned `+`, `-`, `*` (they keep C17
wrapping semantics by design, ARI-6); checked signed arithmetic covers the
runtime cases listed in ARI-6, and the library helpers of ARI-5 remain.

**NIM-9.** Data-race detection is a static lockset analysis with optional
annotations, not a complete happens-before proof: see `docs/spec/models/data-races.md`
and `tests/compiler/concurrency/`. Every result carries a NOT ESTABLISHED note
where the model cannot prove freedom.

**NIM-10.** No full WASM safety claim beyond the demonstrated target checks
(§14, TGT-4: no sanitizer runtime, no threads, no `--auto-runtime`, WASI host
sandbox is host policy), no Windows runtime claim, and no
clean-check-is-safety claim (§1, GEN-6).

**NIM-11.** Not guaranteed to catch: non-constant or non-literal copy lengths,
a flexible-array destination whose dynamic extent is unknown (UNKNOWN in
non-STRICT, rejected in STRICT), signed/unsigned comparisons whose signed
operand is not provably negative, objects without a C+ interface manifest in
non-STRICT (UNKNOWN; STRICT rejects them), and general races beyond the static
lockset model. Regression suites: `tests/compiler/raw_extent/`,
`tests/compiler/abi_manifest/`, `tests/compiler/concurrency/`.

**NIM-12.** No destructor unwinding on exception propagation: `throw` is lowered
to `cplus_exception_raise()` and a `setjmp`/`longjmp` jump past a live owner
does NOT run its destructor. A program that can throw past a live resource is
rejected instead (§7 EXC-3). There is no user-facing non-throwing contract in
C+ 0.3.3; the only proof a call cannot throw is a definition in the same
translation unit whose body contains no `throw`, no call to a throwing helper
(transitively), and no unresolved or indirect call.

## 18. Known divergences

Places where the implementation and this document disagreed while the document
was written. Per §1, the implementation wins in each row; the row exists so the
divergence is not lost.

| # | Divergence | Tracked by | Recorded in |
| --- | --- | --- | --- |
| 1 | A resource type with no destructor is not reported as such: the lowered code calls an undeclared `T_drop`, and the user sees a C undeclared-function error. | #293 §18 | §4 RES-2 |
| 2 | A `~T()` destructor spelling produces `a constructor cannot declare a return type` rather than a diagnostic naming the destructor convention (`T_drop` / `drop`). | #293 §18 | §16 CMP-2 |
| 3 | `cplus_no_cleanup` is referenced by the RAII lowering but is not a documented, tested annotation; only `--legacy-c` and the `goto`/`longjmp` diagnostics cover that ground. | #293 §18 | §17 |
| 4 | The `[CPLUS-ANALYSIS]` fail-closed path was observed once in STRICT mode and could not be reproduced, so DIA-8 is recorded as intent, not as behaviour. | #293 §18 | §15 DIA-8 |

These are diagnostic-quality and honesty issues rather than defects: they change
no program's meaning.

### 18.1 Divergences that were defects, and are resolved

Three behaviours were written into this document as rules, failed their
conformance cases, and were filed as defects. Each is now fixed on `develop`;
the case has been turned from a recorded `unsupported/` entry into a passing or
must-fail case, and the rule above is the corrected truth.

| Former divergence | Issue | Fixed by | Case now |
| --- | --- | --- | --- |
| `nullptr` escaped the `[CPLUS-NONNULL]` check while `NULL` and `0` were rejected, and was rejected in `cplus_nonnull` aggregate initializers | #293 §18 | nullability tightening in `NonNullCheck.cpp` | `s08-nullability/pass/nul_nullptr_is_null.cp`, `tests/compiler/nonnull/neg_nullptr_*.cp` |
| a braced `defer { … }` block ran immediately and again at scope exit | #339 | `sema: reject a non-Exception catch type and defer a braced block once` | `s05-control-flow/pass/ctl_defer_block_once.cp` |
| an in-class field initializer was dropped when the class had a constructor | #336 | `Sema: construct a bare class declaration so field initializers run` | `s11-classes-templates/pass/cls_field_init_with_ctor.cp` |
| `catch (int e)` compiled and reinterpreted the `Exception` | #337 | same commit as #339 | `s07-exceptions/fail/exc_wrong_handler_type.cp` |
| a second explicit destructor call on the same destroyed object was not diagnosed (NIM-7); destroys in mutually exclusive branches were counted as duplicates | #380 | destruction-state tracking in `RaiiLowering` | `s04-resources/fail/res_second_explicit_drop.cp`, `pass/res_explicit_drop_both_branches.cp` |
