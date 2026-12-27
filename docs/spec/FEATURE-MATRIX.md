# C+ 0.3.3 — supported, partial and unsupported matrix

One row per language feature this project advertises. `Status` is one of:

- **Supported** — the specification defines it, the implementation enforces it,
  and a conformance case passes.
- **Partial** — a working subset exists; the row names the gap.
- **Unsupported** — not implemented in 0.3.3; a case records the current
  behaviour so a change to it is visible.

The specification column is the normative text ([cplus-0.3-spec.md](cplus-0.3-spec.md),
by requirement id); the case column is the test under
`tests/spec_conformance/sections/`, abbreviated here as `<section>/<verdict>/<case>`
— for example `s09/fail/bnd_constant_oob.cp` is
`tests/spec_conformance/sections/s09-bounds/fail/bnd_constant_oob.cp`.

## Language surface

| Feature | Syntax | Status | Spec | Case |
| --- | --- | --- | --- | --- |
| Plain C17 source | `.c`, `.cp`, `.h`, `.hp` | Supported | TU-1, TU-2 | `s02/pass/tu_plain_c.c` |
| C ABI / object layout unchanged | — | Supported | GEN-2 | `s02/pass/tu_abi_layout.c` |
| C+ header import | `#include "x.hp"` | Supported | TU-4, TU-5 | `s02/pass/tu_hp_class.cp` |
| Function visibility | `private` / `internal` before a free function | Supported (file / directory call-site rejection; header-tracked, no ABI change) | VIS-1, VIS-2, VIS-3, VIS-4 | `s02/pass/vis_public.cp`, `s02/fail/vis_private_call.cp`, `s02/fail/vis_internal_other_dir.cp` |
| Null pointer constant | `nullptr` | Supported | DEC-2 | `s03/pass/dec_nullptr.cp` |
| Type inference | `auto x = e;` | Supported | DEC-3 | `s03/pass/dec_auto.cp` |
| For-range | `for (T v : arr)` | Supported (arrays, managed allocations) | DEC-4 | `s03/pass/dec_range_for.cp` |
| Default arguments | `f(int a, int b = 2)` | Supported (same TU) | DEC-5 | `s03/pass/dec_default_arg.cp` |
| Declaration in `if` condition | `if (int x = f(); x)` | Supported | DEC-6 | `s03/pass/dec_if_decl.cp` |
| Array length property | `arr.len` | Supported (constant-folded) | DEC-7 | `s03/pass/dec_len_static.cp` |
| Managed allocation length | `p.len` | Supported | DEC-7, OWN-5 | `s06/pass/own_managed_scope.cp` |

## Resources and destruction

| Feature | Syntax | Status | Spec | Case |
| --- | --- | --- | --- | --- |
| Resource type | `resource struct T { … };` | Supported | RES-1 | `s04/pass/res_auto_drop.cp` |
| Destructor convention | `void T_drop(T *)`, `void drop(void)` | Supported | RES-2 | `s04/pass/res_class_drop_method.cp` |
| Automatic destruction on scope exit | — | Supported (reverse declaration order) | RES-3 | `s04/pass/res_two_owners_reverse_order.cp` |
| Destruction on `return` / per iteration | — | Supported | RES-3 | `s04/pass/res_drop_on_return.cp` |
| Implicit copy rejected | `T b = a;` | Supported | RES-4 | `s04/fail/res_implicit_copy.cp` |
| Explicit destruction once | `T_drop(&x)` | Supported | RES-6 | `s04/pass/res_explicit_drop_once.cp` |
| Conditional destruction both paths | `if (c) T_drop(&x); else T_drop(&x);` | Supported (one destroy per path) | RES-6 | `s04/pass/res_explicit_drop_both_branches.cp` |
| Second explicit destruction | `T_drop(&x); T_drop(&x);` | Diagnosed (warning by default, error in STRICT) | RES-7 | `s04/fail/res_second_explicit_drop.cp` |
| Use / move / borrow / return after destroy | `T_drop(&x); ... x ...` | Diagnosed until valid re-initialisation | RES-7 | `s04/fail/res_borrow_after_drop.cp`, `s04/fail/res_move_after_drop.cp` |
| Re-initialisation after destroy | `T_drop(&x); reinit(&x);` | Supported (re-arms automatic destroy) | RES-6, RES-7 | `s04/pass/res_explicit_drop_reinit_again.cp` |
| Arrays of resource elements | `T arr[2];` | Unsupported (rejected under the default policy) | RES-8 | `s04/fail/res_array_of_resources.cp` |
| Return by value | `return r;` | Supported | RES-9 | `s04/pass/res_return_by_value.cp` |

## Control flow and `defer`

| Feature | Syntax | Status | Spec | Case |
| --- | --- | --- | --- | --- |
| Deferred statement | `defer stmt;` | Supported (LIFO) | CTL-1, CTL-2 | `s05/pass/ctl_defer_lifo.cp` |
| Braced defer block | `defer { … }` | Supported (runs once at scope exit; #339 fixed the double run) | CTL-5 | `s05/pass/ctl_defer_block_once.cp` |
| Jump out of a deferred statement | `defer return x;` | Rejected | CTL-4 | `s05/fail/ctl_defer_jump_out.cp` |
| `goto` across a live owner | — | Rejected (warning, fatal by default) | CTL-6 | `s05/fail/ctl_goto_skips_owner.cp` |
| `longjmp` across a live owner | — | Rejected | CTL-6 | `s05/fail/ctl_longjmp_skips_owner.cp` |

## Ownership

| Feature | Syntax | Status | Spec | Case |
| --- | --- | --- | --- | --- |
| Ownership transfer | `cplus_move(x)` | Supported | OWN-2 | `s06/pass/own_move_once.cp` |
| Second move diagnosed | `cplus_move(a)` twice | Supported (warning) | OWN-3 | `s06/fail/own_double_move.cp` |
| Use of a moved-from binding diagnosed | — | Supported (error in STRICT) | OWN-3 | `s06/fail/own_use_after_move.cp` |
| Explicit ownership | `owned T x = init;` | Supported (resource types only) | OWN-4 | `s06/pass/own_owned_declaration.cp` |
| Managed allocation | `managed T *p = cplus_new(T);` | Supported (released at scope exit) | OWN-5 | `s06/pass/own_managed_scope.cp` |
| Double release / use after release | — | Rejected | OWN-6 | `s06/fail/own_double_release.cp` |
| `realloc` into its own binding | `p = realloc(p, …)` | Rejected | OWN-7 | `s06/fail/own_realloc_self.cp` |
| Borrow after owner destruction | — | Rejected | OWN-8 | `s06/fail/own_borrow_after_destroy.cp` |
| Borrow operator | `cplus_borrow(x)` | Unsupported (does not exist) | OWN-9, NIM-6 | `s06/unsupported/own_borrow_operator.cp` |
| Rust-style borrow checker, lifetimes, exclusivity | — | Unsupported | NIM-1 | — |

## Exceptions

| Feature | Syntax | Status | Spec | Case |
| --- | --- | --- | --- | --- |
| Raise and handle | `throw 1; try { } catch (Exception e) { }` | Supported | EXC-1 | `s07/pass/exc_throw_catch.cp` |
| Nested try and rethrow | — | Supported | EXC-4 | `s07/pass/exc_nested_rethrow.cp` |
| Multiple catch clauses | `catch (…) { } catch (…) { }` | Unsupported (rejected) | EXC-2 | `s07/fail/exc_second_catch.cp` |
| `throw` with a live owner | — | Rejected | EXC-3 | `s07/fail/exc_throw_past_owner.cp` |
| Indirect / cross-TU call with live owner | `fp()` / `extern f()` in a try | Rejected in STRICT (DEFAULT permissive, issue #47) | EXC-3 | `s07/fail/exc_extern_call_past_owner.cp`, `s07/fail/exc_fnptr_call_past_owner.cp` |
| Catch parameter type checking | `catch (int e)` | Rejected: `[CPLUS-EXC]` (#337) | EXC-6 | `s07/fail/exc_wrong_handler_type.cp` |
| Catchable runtime violations | `--auto-runtime` | Supported | EXC-5 | `s07/pass/exc_auto_runtime.cp` |
| Destructor unwinding on propagation | — | Unsupported (no unwinding) | EXC-3 | — |

## Nullability and bounds

| Feature | Syntax | Status | Spec | Case |
| --- | --- | --- | --- | --- |
| Non-nullable pointer rule | `int *p = NULL;` | Supported in `.cp`/`.hp` only | NULL-1, NULL-5 | `s08/fail/nul_null_assign.cp` |
| Nullable annotation | `CPLUS_NULLABLE int *p = 0;` | Supported (needs `cplus/cplus.h`) | NULL-3 | `s08/pass/nul_nullable_mark.cp` |
| `nullptr` exempt from the null-constant check | `int *p = nullptr;` | Supported (asymmetry recorded) | NULL-2 | `s08/pass/nul_nullptr_is_null.cp` |
| Provable null dereference | `*p = 1` after `p = nullptr` | Rejected | NULL-4 | `s08/fail/nul_deref_null.cp` |
| Constant subscript bounds | `a[4]` on `int a[4]` | Rejected | BND-1 | `s09/fail/bnd_constant_oob.cp` |
| Multi-dimensional extents | `g[0][4]` on `int g[4][4]` | Rejected | BND-1 | `s09/fail/bnd_multidim_oob.cp` |
| Runtime bounds check | dynamic index | Supported (trap, exit 134) | BND-2 | `s09/runtrap/bnd_runtime_oob.cp` |
| One-past pointer formation | `a + 4` | Supported | BND-3 | `s09/pass/bnd_one_past_form.cp` |
| One-past dereference | `*(a + 4)` | Rejected | BND-4 | `s09/fail/bnd_one_past_deref.cp` |
| Bounds checks under `--legacy-c` | — | Disabled | BND-5, DIA-4 | `s15/pass/dia_legacy_disables_bounds.cp` |

## Arithmetic

| Feature | Syntax | Status | Spec | Case |
| --- | --- | --- | --- | --- |
| C conversion rules unchanged | — | Supported (no diagnostics) | ARI-1 | `s10/pass/ari_narrowing_unchanged.cp` |
| Fold-visible signed overflow | `INT_MAX + 1` | Rejected | ARI-2, ARI-3 | `s10/fail/ari_const_overflow.cp` |
| Division by zero | `10 / zero` | Rejected | ARI-2 | `s10/fail/ari_div_zero.cp` |
| Allocation extent wrap | `malloc(sizeof(T) * n)` | Rejected | ARI-4 | `s10/fail/ari_alloc_wrap.cp` |
| Checked arithmetic helpers | `int32_add_checked(…)` | Supported (library) | ARI-5 | `s10/pass/ari_checked_helpers.cp` |
| Instrumented `+`, `-`, `*` at run time | — | Unsupported | ARI-6, NIM-8 | — |

## Classes and templates

| Feature | Syntax | Status | Spec | Case |
| --- | --- | --- | --- | --- |
| Class with methods | `class T { … };` | Supported | CLS-1 | `s11/pass/cls_methods_this.cp` |
| Receiver spellings | `self`, `this` | Supported | CLS-1 | `s11/pass/cls_methods_self.cp` |
| Layout is the field layout | — | Supported | CLS-2 | `s11/pass/cls_layout.cp` |
| Constructor and call sugar | `T x = T(args);` | Supported | CLS-3 | `s11/pass/cls_constructor.cp` |
| `= default` / `= delete` | — | Supported | CLS-3 | `s11/pass/cls_deleted_constructor.cp` |
| Field initializers with a constructor | `int x = 5;` + `T(void){}` | Supported (#336) | CLS-3 | `s11/pass/cls_field_init_with_ctor.cp` |
| Out-of-line method definition | `int T::m(void) { }` | Supported | CLS-4 | `s11/pass/cls_out_of_line.cp` |
| Class / struct templates | `template <typename T> struct Box` | Supported (monomorphised) | CLS-5 | `s11/pass/cls_template_box.cp` |
| Function templates | `template <typename T> T f(T)` | Supported | CLS-5 | `s11/pass/cls_function_template.cp` |
| Explicit / partial specialisation | `template <> struct Box<int>` | Unsupported (rejected) | CLS-6 | `s11/fail/cls_template_specialisation.cp` |
| Inheritance, virtual dispatch | `class D : public B`, `virtual` | Unsupported (rejected) | CLS-7, NIM-4 | `s11/fail/cls_inheritance.cp` |
| Class-member access control | `public:` / `private:` in a class body | Partial (accepted, not enforced; function visibility is VIS-1–VIS-5) | CLS-7 | — |

## Library, FFI and targets

| Feature | Syntax | Status | Spec | Case |
| --- | --- | --- | --- | --- |
| CTL vector | `#include "stdlib/vector.hp"` | Supported | LIB-2 | `s12/pass/lib_vector.cp` |
| CTL map with managed-string keys | `map<string<arena>, int, data_stack>` | Supported | LIB-2 | `s12/pass/lib_map_string_key.cp` |
| CTL string | `string s = string("x");` | Supported | LIB-2 | `s12/pass/lib_string.cp` |
| Format-free printing | `print`, `println`, `print_fmt` | Supported | LIB-4 | `s12/pass/lib_print.cp` |
| Format-free scanning | `scan(x)` | Supported | LIB-4 | `s12/pass/lib_scan.cp` |
| Fixed-width aliases | `int8` … `uint64` | Supported (library typedefs) | LIB-5 | `s12/pass/lib_advanced_types.cp` |
| Ordinary C calls | any C library function | Supported | FFI-1 | `s13/pass/ffi_c_call.cp` |
| Call-boundary diagnostics | format mismatch | Supported (surfaced) | FFI-2 | `s13/fail/ffi_format_mismatch.cp` |
| Trust annotation | `__attribute__((cplus_trusted))` | Unsupported (unknown attribute) | FFI-1, NIM-5 | `s13/unsupported/ffi_trusted_attribute.cp` |
| Native target | host Clang | Supported | TGT-1 | `s14/pass/tgt_host_native.cp` |
| `c+ --target=wasm32-wasi` | — | Unsupported (no such driver target) | TGT-2 | `s14/targets/policy.md` |
| WebAssembly safety claims | — | Not claimed | TGT-4, NIM-10 | — |

## Diagnostics and modes

| Feature | Syntax | Status | Spec | Case |
| --- | --- | --- | --- | --- |
| Safe mode default, warnings fatal | — | Supported | DIA-2 | `s05/fail/ctl_goto_skips_owner.cp` |
| STRICT fail-closed findings | `--strict` | Supported | DIA-1, DIA-2 | `s15/fail/dia_strict_keeps_goto_error.cp` |
| Legacy C mode (no C+ analysis) | `--legacy-c` | Supported, unsafe by definition | DIA-3, DIA-4 | `s15/pass/dia_legacy_disables_bounds.cp` |
| Stable diagnostic codes | `[CPLUS-<CODE>]` | Supported | DIA-5 | every `fail/` case |
| JSON diagnostics | `--diagnostics-format=json` | Supported | DIA-7 | `s15/fail/dia_json_format.cp` |
| Fail-closed on an unbuildable safety AST | `[CPLUS-ANALYSIS]` | Recorded, not reproducible | DIA-8 | — |
