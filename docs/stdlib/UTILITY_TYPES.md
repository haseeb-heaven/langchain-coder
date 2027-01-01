# Generic utility types

C+ class templates monomorphise per type argument, so the utility wrappers are
real generic types rather than a fixed list of concrete payloads. The old
concrete wrappers (`optional_int`, `result_double`, `variant_string_int`, …)
stay in place so existing callers keep compiling.

| Type | Header | Status |
| --- | --- | --- |
| `Optional<T>` | `stdlib/optional.hp` | implemented and verified |
| `Result<T, E>` | `stdlib/advanced_result.hp` | implemented and verified |
| `Variant<T1, T2>` | `stdlib/advanced_variant.hp` | implemented and verified (two alternatives) |
| `Pair<T1, T2>` | `stdlib/utility.hp` | implemented and verified |
| `Reference<T>` | `stdlib/utility.hp` | implemented and verified |
| `FunctionReference<R, A>` | `stdlib/utility.hp` | implemented and verified (unary function) |
| `swap_values<T>` | `stdlib/utility.hp` | implemented and verified |
| `Variant<T...>` (variadic) | — | missing: variadic template packs are rejected (`tests/compile_fail/class_template_variadic.cp`) |
| Type traits / `numeric_limits` | — | missing: no template specialisation (`tests/compile_fail/class_template_full_specialisation.cp`) |
| Lambdas / multi-argument callables | — | missing: C+ has no lambda syntax; a lambda is rejected by the C backend as an expression |
| `source_location`, strong typedefs, comparison utilities | — | missing: no call-site reflection or tag-based strong types |

## Examples

```c++
Optional<int> found = Optional<int>(42);
Optional<int> empty = Optional<int>();
Optional<int> deduced = optional_some(7);
Optional<int> nothing_at_all = optional_none<int>();

Result<int, int> ok = result_ok<int, int>(42);
Result<int, int> bad = result_error<int, int>(7);
Result<int, int> unset = Result<int, int>();   /* detectable invalid state */

Variant<int, double> value = variant_first<int, double>(3);
Variant<string, int> text = Variant<string, int>();
text.set_first(string("alpha"));

Pair<int, double> pair = Pair<int, double>(4, 2.5);
Reference<int> ref = make_reference<int>(&target);
FunctionReference<int, int> callback = FunctionReference<int, int>(&twice);
```

## Semantics

- Every wrapper stores its payload inline (no heap).
- `get()`/`get_error()`/`get_first()`/`get_second()` copy only when the
  matching state is active and return 0 otherwise; the `*_pointer()` methods
  return a borrow (NULL when inactive).
- An owning payload (for example `string`) is zeroed while inactive and is
  destroyed exactly once when the wrapper leaves scope. `reset()` only clears
  the state tag; it never drops the payload a second time.
- `swap_values<T>` transfers ownership through `cplus_move`, so an owning
  payload such as `string` is exchanged without a double free.
- Passing an owning payload through a free factory function template
  (`optional_some`, `result_ok`, …) is not supported by the current lowering
  for class-typed arguments; construct the wrapper directly and use
  `set_error()` / `set_first()` instead.

## Limitations with reproducers

- Variadic templates: `template <typename... Ts>` is rejected with
  "variadic template parameters are not supported".
- Explicit/partial specialisation: rejected with "explicit template
  specialisation is not supported", so trait-style compile-time predicates
  and `numeric_limits` cannot be expressed yet.
- Nested template arguments mixed between a direct type spelling and a
  function-template deduction produce two different mangled names: calling
  `optional_some(inner)` where `inner` is an `Optional<int>` fails at the C
  backend with a mismatched `Optional__cpt_Optional__cpt_int` versus
  `Optional__cpt_Optional_int_`. Direct construction of the nested wrapper
  works and is what the tests exercise.
- Lambdas are not part of C+: a lambda expression reaches the backend and is
  reported as "expected expression".

## Tests

- `tests/stdlib/utility_types_test.cp` — 54 checks (states, checked access,
  nested, owning payload balance, callables).
- `tests/stdlib/variant_types_test.cp` — 22 checks (variant states, switching,
  owning payload, nested variant).
