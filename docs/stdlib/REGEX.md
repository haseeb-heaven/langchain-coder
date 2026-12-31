# Regular expressions (`stdlib/regex.hp`)

`Regex` is a value type over the POSIX extended regular expression engine
(`<regex.h>`: `regcomp` / `regexec` / `regerror` / `regfree`). No regex engine
is implemented in this repository. POSIX ERE is available in the C library on
macOS, Linux and other POSIX systems; it is not part of the Windows C runtime.

```cpp
#include "stdlib/regex.hp"

error err = error();
Regex re = Regex("([a-z]+)-([0-9]+)", &err);   // err set when pattern is invalid
if (!re.valid()) { println(err.message()); }
if (re.matches("abc-123")) { ... }

size_t begin = 0;
size_t end = 0;
re.find("xx abc-123", 0, &begin, &end, &err);
string out = string("");
re.replace("a-1 b-22", "#$2/$1#", &out, &err);   // "#1/a# #22/b#"
out.drop();
re.drop();
```

## API

| Member | Behaviour |
| --- | --- |
| `Regex(pattern, Error *err)` | Compiles `pattern` as POSIX ERE. An invalid pattern leaves the receiver `valid() == 0` and sets `err` (category `STDLIB_CATEGORY_INVALID`); an over-long pattern or allocation failure is reported the same way. |
| `valid()` | `1` when a compiled regex is owned, `0` after a failed constructor or `drop()`. |
| `matches(input)` | `1` when the pattern matches anywhere in `input` (unanchored search, like `regexec`), `0` otherwise (also `0` for NULL or over-budget input). Anchor with `^...$` for a whole-string check. |
| `find(input, start, *begin, *end, err)` | Finds the first match at or after byte offset `start`. Returns `1` and writes the half-open byte range when matched, `0` for no match at or after `start`, `-1` with `err` set for an invalid receiver, NULL input, `start` past the input, or an over-budget input. A zero-length match is still a match (`begin == end`). |
| `replace(input, replacement, *out, err)` | Replaces every non-overlapping match in `input` and stores the owning result in `out`. `$0`..`$9` expand to captured groups, `$$` to a literal `$`; any other `$` is a literal. Zero-length matches advance one byte so replacement always terminates. On failure `out` is untouched and `err` is set. |
| `drop()` | Releases the compiled regex. Calling it again is inert. |

`out` is a C+ `string`: it owns its buffer, the caller releases it with
`drop()`. These helpers never expose the internal `malloc` buffer.

## Limits

| Limit | Default | Macro |
| --- | --- | --- |
| Pattern length | 4096 bytes | `REGEX_MAX_PATTERN_LENGTH` |
| Input length | 1 MiB | `REGEX_MAX_INPUT_LENGTH` |
| Replacement result | 4 MiB | `REGEX_MAX_OUTPUT_LENGTH` |
| Captured groups | 0..9 (+ `$0` whole match) | `REGEX_MAX_GROUPS` (fixed 10) |

Over-budget input is refused before `regexec` runs. Groups beyond the capture
array are still matched by POSIX but not exposed. Inputs are NUL-terminated
C strings: an embedded NUL ends the input. There is no wall-clock timeout; the
input length budget is the bound on match work.

## Notes

- `regcomp(..., REG_EXTENDED)` supports ERE syntax (`+`, `?`, `|`, `{m,n}`,
  `(...)`), not PCRE features such as lookaround, backreferences or lazy
  quantifiers.
- The regex is compiled once and reused; `regexec` is called with the offset
  pointer plus `REG_NOTBOL` for `start > 0` (and after the first match in
  `replace`) so `^` keeps anchoring to the start of the whole input.
- An allocation failure or invalid argument never returns a partial result.
