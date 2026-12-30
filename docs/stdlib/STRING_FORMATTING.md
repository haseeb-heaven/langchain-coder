# Native formatting of C+ strings

`print`, `println`, `print_fmt` and `println_fmt` format the C+ string types
natively through `{}`; no `.c_str()` call is required.

```cpp
#include "cplus/cplus.h"
#include "stdlib/string.hp"
#include "stdlib/vector_string.hp"

string name = string("Heaven");
println("Hello, {}", name);            // Hello, Heaven
print("Name: {}\n", name);             // Name: Heaven
string_view view = name.to_view();
println("view={}", view);              // view=Heaven
vector_string words = string_split_whitespace(&name);
println("first={}", words.first());    // first=Heaven
println("trim={}", string(" x ").trim());
```

## Supported types

- `string` from `stdlib/string.hp`, including values returned by stdlib string
  operations (`trim()`, `copy_from()`, `split_whitespace()`, `vector_string`
  elements).
- `string_view` from `stdlib/string.hp`.  The formatter keeps the existing
  lifetime check: an owner-bound view whose owner has been dropped formats as
  empty instead of dereferencing retired storage.
- The managed `string<policy>` CTL strings from `stdlib/ctl/string.hp` when
  passed as a named value.

## Byte-length semantics

A C+ string is printed from its stored byte count, not by scanning for a NUL
terminator.  Embedded NUL bytes are therefore part of the value:

```cpp
char raw[4] = {'a', '\0', 'b', 'c'};
string_view view = string_view(raw, 4u);
print("{}", view);                     // writes all four bytes: a, NUL, b, c
```

An invalid or released string prints as empty; nothing is read past its stored
length.

## Format syntax

- `{}` consumes the next value in order.
- `{expr}` is the named interpolation form lowered to positional arguments.
- `{{` and `}}` are escaped literal braces: `println("{{{}}}", 42)` prints
  `{42}`.
- Primitive formatting (integers, floating point, `char`, `_Bool`, C strings)
  is unchanged.
- The formatter still accepts a bit-field operand (integer promotion), and a
  char-array argument keeps its known object extent from #969/#982.
