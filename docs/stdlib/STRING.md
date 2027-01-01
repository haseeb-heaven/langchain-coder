# `string` and `string_view`: std::string-parity API

`stdlib/string.hp` provides the owning `string` and the borrowed `string_view`.
This page lists the API surface after the modernization pass and the contracts
each method keeps. Every operation that can fail is failure-atomic: on `-1`
the string is byte-for-byte what it was before the call.

```cpp
#include "stdlib/string.hp"
string line = string("");
if (line.read_line() == STDLIB_OK)
    line.append("!");
```

## Reading a line: no fixed buffer cap

`string::read_line()` (alias `read()`) reads one line from `stdin` directly
into the string. It grows the buffer with the line as bytes arrive, so there is
no 512-byte scratch limit and a long line is stored whole, never truncated.

- Returns `STDLIB_OK` after a line (the trailing `\n`, or a CRLF / lone CR line
  ending, is removed).
- Returns `STDLIB_EOF` when end of input precedes the first byte.
- Returns `-1` on a stream error or refused growth.

Both failure returns leave the previous contents and any live view unchanged.

## Owning `string` API

| Group | Methods |
| --- | --- |
| Size / state | `size()`, `len()`, `length()`, `empty()`, `is_empty()`, `valid()`, `capacity()`, `is_valid_utf8()` |
| Whole-string | `assign(s)`, `assign_n(p, n)`, `c_str()`, `data()`, `equals(s)`, `compare(s)`, `clear()`, `copy_from(other)` |
| Append | `append(s)`, `push(s)`, `append_n(p, n)`, `append_str(other)`, `push_back(c)` |
| Insert / erase | `insert(pos, s)`, `erase(pos, n)`, `replace(from, to)`, `replace_at(pos, n, s)`, `remove(s)`, `pop_back()` |
| Resize / capacity | `reserve(n)`, `resize(n, fill)`, `shrink_to_fit()`, `swap(other)` |
| Access | `at(i)`, `at_checked(i, &out)`, `first()`, `front()`, `last()`, `back()` |
| Search | `find(s)`, `find_from(s, pos)`, `rfind(s)`, `find_first_of(set)`, `find_last_of(set)`, `find_first_not_of(set)`, `find_last_not_of(set)`, `contains(s)`, `starts_with(s)`, `ends_with(s)` |
| Substrings | `substr_new(pos, n)` (owning), `substr(pos, n, out, out_size)` (caller buffer), `field`, `split`, `split_whitespace_into`, `split_pattern`, `count_fields` |
| Views | `to_view()` |
| Lifecycle | `drop()` |

### Search contract

All searches work over the byte window (`chars`, `count`), not a C string, so
embedded NUL bytes are data. `find*` methods return the byte offset or `-1`;
`find_from(needle, pos)` returns `-1` when `pos > size()`. `find_first_of` and
friends take a set of characters and never treat the set's NUL terminator as a
member.

### Modification contract

- `insert(pos, s)` and `replace_at(pos, n, s)` refuse `pos > size()` with `-1`.
- `erase(pos, n)` clamps `n` to `size() - pos` and refuses `pos > size()`.
- `replace_at` accepts a `text` pointer into the string's own buffer (the fresh
  buffer is filled before the old one is released); `insert` refuses an
  aliased source with `-1` instead of copying from a moved buffer.
- `append_str(this)` (self-append) and `append_n` of an own slice are supported.
- `resize(n, fill)` truncates or extends with `fill`; `shrink_to_fit()` and
  `reserve(n)` are failure-atomic.
- In-place shape changes (`assign`, `erase`, `resize` down, `pop_back`,
  `replace_at` shrink, `read_line`) retire and republish the view token, so a
  `string_view` taken earlier fails closed instead of reading moved bytes.

### Access contract

`at(i)` keeps the C+ compatibility result (`'\0'` out of range) because
existing code and tests rely on it. `at_checked(i, &out)` is the checked form:
it returns `0` and stores the byte only when `i < size()`, otherwise `-1` and
leaves `*out` untouched.

## `string_view` API

Views are read-only and allocate nothing: `size()`, `len()`, `length()`,
`is_empty()`, `at(i)`, `first()`, `last()`, `data()`, `raw_data()`,
`equals(s)`, `equals_view(other)`, `find(s)`, `find_from(s, pos)`,
`contains(s)`, `starts_with(s)`, `ends_with(s)`, `is_valid_utf8()`,
`is_live()`.

A view taken from `string::to_view()` carries a lifetime token. After the owner
reallocates, clears or drops, `is_live()` is `0` and every accessor fails
closed (`data()` NULL, `at()` `'\0'`, `find()` `-1`, `equals_view()` `0`).

## Out of scope

`string<policy>` (the CTL-backed managed string in `stdlib/ctl/string.hp`) is a
separate type; this page covers the RAII `string` / `string_view` pair only.
