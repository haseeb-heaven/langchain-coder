# Validation (`stdlib/validation.hp`)

Small, reusable checks for user input, configuration values and structured
records. Every function returns `STDLIB_OK` or `STDLIB_FAIL` and reports
through the existing `error` record (`stdlib/error.hp`). `err` is reset at
entry; output pointers are written only on success; a NULL field name is
reported as `value` in the message.

```cpp
#include "stdlib/validation.hp"

error err = error();
if (validate_email("email", input, &err) != STDLIB_OK)
    println("invalid:", err.message());

int port = 0;
if (validate_config_int("port", "8080", 1, 65535, &port, &err) != STDLIB_OK)
    println(err.message());
```

## Free functions

| Function | Accepts | Rejects |
| --- | --- | --- |
| `validate_required(field, value, err)` | non-NULL, non-empty | NULL or `""` (whitespace is data here) |
| `validate_string(field, value, min, max, err)` | byte length in `[min, max]` | NULL, out of range, `min > max` |
| `validate_utf8(field, value, err)` | well-formed UTF-8 (RFC 3629, via `stdlib_utf8_validate`) | malformed sequences; category `STDLIB_CATEGORY_UTF8` |
| `validate_int_range(field, value, min, max, err)` | `min <= value <= max` | outside range, `min > max` |
| `validate_double_range(field, value, min, max, err)` | finite value in range | NaN, outside range, `min > max` |
| `validate_email(field, value, err)` | email-like structure | see below |
| `validate_path(field, value, err)` | POSIX-style path syntax | see below |
| `validate_config_bool(field, value, *out, err)` | `true/false/yes/no/on/off/1/0` (case-insensitive) | anything else |
| `validate_config_int(field, value, min, max, *out, err)` | strict decimal integer, optional surrounding spaces/tabs, leading `+`/`-`, 32-bit range, then bounds | junk, overflow, out of range |
| `validate_config_double(field, value, min, max, *out, err)` | `strtod` syntax with optional surrounding spaces/tabs, finite, then bounds | junk, NaN, infinity, out of range |
| `validate_config_choice(field, value, allowed, count, **out, err)` | exact match in a caller array of allowed strings | no match, empty list |

`validate_config_*` and `validate_config_choice` are failure-atomic: a failed
conversion leaves `*out` untouched.

### Email-like rules

`validate_email` is a structural check, not RFC 5322 and not a deliverability
check: total length <= 254; exactly one `@`; no whitespace or control
characters; local part 1..64 bytes of ASCII `A-Z a-z 0-9 . ! # $ % & ' * + - /
= ? ^ _ ` { | } ~` with no leading/trailing dot and no `..`; domain 1..253
bytes of at least two dot-separated labels, each 1..63 bytes of `A-Z a-z 0-9`
or `-` and not starting or ending with `-`.

### Path rules

`validate_path` checks POSIX-style `/`-separated syntax only; it never touches
the filesystem (use `stdlib/fs.hp` for existence). Rejected: empty path,
control characters, more than 4096 bytes total, more than 255 bytes per
segment, empty segments (`a//b`, trailing `/`), and `.` or `..` segments. A
leading `/` is allowed. Windows drive paths and backslashes are not special
and are treated as ordinary characters.

## Structured input: `validator`

`validator(Error *status)` collects the first failing field of a record:

```cpp
validator record = validator(&err);
record.required("name", name);
record.string_range("name", name, 1, 64);
record.integer_range("port", port_text, 1, 65535, &port);
record.number_range("ratio", ratio_text, 0.0, 1.0, &ratio);
record.email("email", email);
record.path("file", file);
record.choice("mode", mode_text, modes, mode_count, &mode);
if (!record.valid())
    println(record.first_field_name(), err.message());
```

Once a check fails, `valid()` is `0`, `first_field_name()` names the first
failing field, later checks return `STDLIB_FAIL` without overwriting the first
error. Each method maps to its free-function counterpart.
