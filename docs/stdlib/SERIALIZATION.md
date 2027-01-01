# Serialization foundation (`stdlib/serialization.hp`)

A thin layer over the existing JSON implementation (`stdlib/json.hp`, yyjson)
that fixes ownership, malformed-input behaviour, versioning and budgets.
There is no second serializer and no reflection: structured records are
encoded and decoded field by field.

```cpp
#include "stdlib/serialization.hp"

string out = string("");
json_builder builder = json_builder();
builder.add_int("stars", 5, &err);
builder.add_string("name", "cplus", &err);
serialization_write_builder(&builder, &out, &err);
// out == "{\"stars\":5,\"name\":\"cplus\"}"
out.drop();
builder.drop();
```

## Ownership

- Every output is a C+ `string` passed by pointer. It owns its buffer and is
  released with `drop()`. The `char *` returned by yyjson is copied and freed
  inside these helpers; callers never call `json_free()` on serialized output.
- Outputs are failure-atomic: on `STDLIB_FAIL` the caller's `string` keeps its
  previous contents and `err` is set.
- Inputs are borrowed only for the duration of the call.

## Malformed input

`serialization_encode`, `serialization_encode_file` and
`serialization_read_versioned` parse with `json` / `json_parse_file`. A
malformed document returns `STDLIB_FAIL` with `err` set by json.hp
(`STDLIB_CATEGORY_INVALID`; `STDLIB_CATEGORY_RANGE` for a budget violation).
No partial document is written to the output.

## Versioning

`serialization_write_versioned(payload, out, err)` validates and normalizes
`payload` and writes:

```json
{"version":1,"payload":<normalized payload>}
```

`serialization_read_versioned(text, out, err)` returns the normalized payload
only when the envelope has exactly two keys, an integer `version` equal to
`SERIALIZATION_VERSION`, and a `payload` member. Any other version, a missing
payload, extra keys or a malformed envelope is an error — fields are never
silently dropped. Bump `SERIALIZATION_VERSION` only for an incompatible
envelope or payload change; readers reject versions they do not know instead
of guessing.

## Limits

| Limit | Default | Source |
| --- | --- | --- |
| Input nesting depth | 16384 | `CPLUS_JSON_MAX_DEPTH` (`json.hp`) |
| Input length | 64 MiB | `CPLUS_JSON_MAX_INPUT_LENGTH` (`json.hp`) |
| Serialized output | 64 MiB | `SERIALIZATION_MAX_OUTPUT_LENGTH` |

Depth and length are checked before yyjson allocates, so hostile nesting or
over-long input is refused before parsing. All three macros can be overridden
at build time.

## API

| Function | Purpose |
| --- | --- |
| `serialization_write_view(view, *out, err)` | Serialize a borrowed `json_view` (root or member) to `out`. |
| `serialization_write_builder(builder, *out, err)` | Serialize a `json_builder`; the builder keeps its document and can be reused or dropped separately. |
| `serialization_encode(source, *out, err)` | Parse JSON text under json.hp's budgets and emit normalized text. |
| `serialization_encode_file(path, *out, err)` | Same for a file path (bounded read, budget-checked before parsing). |
| `serialization_write_versioned(payload, *out, err)` | Write the versioned envelope around a valid JSON payload. |
| `serialization_read_versioned(text, *out, err)` | Validate the envelope and emit the payload. |
