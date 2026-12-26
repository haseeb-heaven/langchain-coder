# C+ compiler API — hosted functions

The `/v1` service in [`services/api/`](../services/api/README.md) runs the native
`c+` toolchain and needs a machine to run it on. These functions answer the same
kind of request from a serverless deployment by running the WebAssembly compiler
the browser playground already uses: the C+ lowering frontend, Clang wasm and
wasm-ld, with the linked module executed under the WASI shim.

| Endpoint | Does | Executes submitted code |
| --- | --- | --- |
| `GET /` | Landing page listing the endpoints with curl examples | no |
| `GET /api/version` | API version, engine, capabilities, limits, auth mode | no |
| `GET /api/health` | Every bundled asset the pipeline needs, plus the execution sandbox | no |
| `POST /api/check` | Compile verdict and diagnostics | no |
| `POST /api/compile` | Compile verdict plus artifact metadata (`wasm_module`); the bytes are opt-in | no |
| `GET /api/artifacts/{artifact_id}` | Retrieve a compiled module by its caller-bound id (per-instance memory, short TTL) | no |
| `POST /api/run` | Compile verdict, then runs the module | **yes, in WASI** |

Statuses, diagnostics and problem types are the `/v1` contract's, imported from
the same modules (`services/api/src/*`) rather than restated, so a client that
understands one understands the other.

## What is different about this engine

- **No native safety analysis.** The lowering path runs the C+ checks that live
  in the frontend (static bounds, non-null, RAII, exception frames, and the
  token-level lifetime/escape/borrow checks) but not the native AST ownership analysis,
  so every response reports `safety.memory_safety_checked: false`. Its toolchain identity reports
  `frontend: {id: "wasm_frontend_llvm_free", parity: "reduced_lowering_only"}`,
  and because the fixed flags pass no `-Werror`,
  `safety.warnings_as_errors` is `false`.
- **A real sandbox, unlike `/v1`.** A submitted program gets no host filesystem
  (the WASI filesystem is in-memory and nothing is preopened) and no sockets —
  the WASI build has no socket calls at all. `/v1` reports
  `filesystem: not_isolated, network: enabled` for the same program.
- **No compiler flags.** The lowering path takes fixed arguments, so
  `options.strict`, `options.opt`, `sanitizers`, `defines` and the rest are
  rejected with `422` and the field named, instead of being accepted and
  ignored.
- **`mode` is `safe` only.** `legacy_c` needs the native toolchain: use `/v1`.

## Limits

| Limit | Value |
| --- | --- |
| Source | 1 MiB |
| Request body | 1.25 MiB (1 MiB source plus a 256 KiB JSON envelope), else `413` |
| stdin | 64 KiB |
| argv | 16 entries, 128 characters each |
| Captured stdout + stderr | 64 KiB, then `RESOURCE_EXCEEDED` with truncation flags |
| Guest memory | 64 MiB hard maximum on the module's linear memory, then `RESOURCE_EXCEEDED` with `limit_kind: "memory"` |
| Artifact inline opt-in | 768 KiB (`max_inline_artifact_bytes`); larger modules keep their sha256 and real `byte_length` with `inline_base64: null` and `inline_omitted_reason`, never truncated |
| Stored artifact size | 8 MiB (`max_artifact_bytes`); a larger module is not stored and returns `retrieval_unavailable_reason` |
| Artifact store | 64 entries / 32 MiB per warm instance, 300 s TTL (`artifact_ttl_seconds`), evicted oldest-first |
| Compile budget | 20 s |
| Run budget | 25 s, then `TIMEOUT` |
| Rate limit | 10 requests per 60 s per caller |
| Compile scope | 10 requests per 60 s per caller (`/api/check`, `/api/compile`) |
| Execution scope | 4 requests per 60 s per caller (`/api/run`, which also spends the compile scope) |
| Concurrent jobs | 4 per warm function instance |
| Daily quota | 100 requests per UTC day per caller |

A caller is an API key when `CPLUS_API_KEYS` is set, otherwise the client IP
from `x-forwarded-for` (first address) or `x-real-ip`. A missing address shares
one anonymous bucket. Admitted responses carry `x-ratelimit-limit`,
`x-ratelimit-remaining` and `x-ratelimit-reset`; over the overall limit the
response is `429` with `urn:cplus:problem:rate-limited`, over the quota it is
`429` with `urn:cplus:problem:quota-exceeded`, over the compile scope it is
`429` with `urn:cplus:problem:compile-rate-limited` and over the execution
scope `429` with `urn:cplus:problem:execution-rate-limited`, all with
`Retry-After`. A request refused because the instance is already running its
share of jobs is `429` `urn:cplus:problem:concurrency-limited` with
`Retry-After: 1`.

These counters live in the memory of one warm function instance. A cold start
resets them, parallel instances do not share them, and a caller who rotates IP
addresses can exceed them. So this bounds one instance's rate and spent
compute: it is **not** a deployment-wide request quota and **not** a
deployment-wide concurrency limit, and no such guarantee is claimed. Set keys
to make callers accountable. The defaults can be changed with
`CPLUS_API_RATE_LIMIT_REQUESTS`, `CPLUS_API_RATE_LIMIT_WINDOW_MS` (minimum
1000), `CPLUS_API_DAILY_QUOTA` (minimum 1), `CPLUS_API_RATE_LIMIT_COMPILE_REQUESTS`,
`CPLUS_API_RATE_LIMIT_RUN_REQUESTS` and `CPLUS_API_MAX_CONCURRENT_JOBS`;
`GET /api/version` reports the values in force, the storage
(`warm_function_instance_memory`) and the concurrency scope
(`per_warm_function_instance`).

A program that never returns cannot be signalled once it is inside
`wasi.start`, so the pipeline runs in a worker thread the handler terminates
when the budget expires. The wall-clock budget is therefore enforced by worker
termination; CPU time is not measured or limited separately, because a worker
thread has no per-thread CPU limit and the process-wide POSIX limits would apply
to the whole function, so a CPU-bound program simply runs until the wall-clock
budget terminates it (`cpu_time_ms` is `null` and `cpu_time_ms` stays in
`unenforced_limits`). The linked guest module carries a 64 MiB maximum on its
linear memory: the WebAssembly engine rejects any `memory.grow` past it, so a
program that allocates without bound cannot grow the host process without
bound. When a run leaves its linear memory at that ceiling, the response is
`RESOURCE_EXCEEDED` with `limit_kind: "memory"` and a stderr note, rather than a
crash.
`peak_memory_kb` is reported for runs that return to the host (WebAssembly
memory never shrinks after a run, so the final size is the peak); a terminated
worker's usage is not observable and stays `null`.

Both budgets can be tightened (or raised further on a plan that allows it) with
`CPLUS_API_COMPILE_BUDGET_MS` and `CPLUS_API_RUN_BUDGET_MS`.

These are not laptop numbers: on the deployed functions a trivial compile and
run takes 6-9 s and one that includes the whole managed-string header takes
15–18 s, against roughly 1 s for the same program locally, because Clang and LLD
are instantiated per request. The function limit is 60 s.

## Artifacts

`POST /api/compile` returns artifact metadata only by default:

```json
{ "kind": "wasm_module", "media_type": "application/wasm", "byte_length": 12345,
  "sha256": "…", "artifact_id": "…", "url": "/api/artifacts/…", "expires_at": "…" }
```

`inline_base64` is **not** in the default response. To get the bytes in the
response, opt in with `"inline_artifact": true` in the request body; the
response then also carries `inline_base64` and `inline_truncated: false`.
A module larger than the inline limit is never truncated or corrupted: the
bytes are omitted, `inline_base64` is `null`, and
`inline_omitted_reason: "artifact_exceeds_inline_limit"` plus
`inline_limit_bytes` and the real `byte_length` say why.

Without the opt-in, a module that fits `max_artifact_bytes` is kept in a
bounded in-memory map on the warm function instance and addressed by
`GET /api/artifacts/<artifact_id>`, which returns `application/wasm` with an
`x-artifact-sha256` header. Ids are 128-bit random values, never derived from
the caller or a path, **and** each entry is bound to the caller identity digest
the rate limiter already computes (the API-key digest when `CPLUS_API_KEYS` is
set, otherwise the client-IP digest). A request from another caller for the
same id gets `404 urn:cplus:problem:artifact-not-found` — the same answer as an
unknown, malformed or expired id — so existence is never leaked with a 403.

These functions are stateless. The store is bounded by
`CPLUS_API_ARTIFACT_STORE_ENTRIES` (default 64) and
`CPLUS_API_ARTIFACT_STORE_BYTES` (32 MiB), and every entry expires after
`CPLUS_API_ARTIFACT_TTL_SECONDS` (default 300, minimum 1). A cold start, another
instance, or a separate serverless function (on Vercel `/api/compile` and
`/api/artifacts/[id]` are different functions with separate memory) means the
artifact is gone and retrieval returns `404`; compile again or use
`inline_artifact: true`, which is the only path guaranteed to return the bytes.
The size caps `CPLUS_API_MAX_ARTIFACT_BYTES` (8 MiB) and
`CPLUS_API_INLINE_ARTIFACT_BYTES` (768 KiB) bound what is stored and inlined.
`GET /api/version` reports all of these under `limits` and the artifact
capability block under `capabilities.artifacts`.

## Authentication

Set `CPLUS_API_KEYS` to a comma-separated list and every `POST` to
`/api/check`, `/api/compile` and `/api/run` requires
`Authorization: Bearer <key>`; a missing or wrong key is `401`
`urn:cplus:problem:unauthenticated`. `GET /api/version` and `GET /api/health`
stay open, and without keys `GET /api/version` reports `auth: "none"` and the
compiler is public, rate-limited per client IP.

**Whether a given deployment requires keys depends on its environment.** This
repository's defaults allow an open deployment with the rate limit and quota
above; setting `CPLUS_API_KEYS` and redeploying closes it.

## Retention

Nothing from a request is persisted by the service:

- Source and stdin are held in memory for the duration of the request only;
  they are never written to disk or logged.
- The compiled module is returned inline in the response body only when the
  request opts in with `inline_artifact: true`. Otherwise its bytes are held in
  the warm function instance's bounded in-memory artifact store (see
  [Artifacts](#artifacts)) until the TTL expires, a later compile evicts them,
  or the instance recycles; they are never written to disk.
- Application logs contain neither source nor program output. The hosting
  platform's own access logs (request metadata such as path and status) are
  outside the function's control.
- Rate-limit, quota and concurrency counters hold only a SHA-256 digest of the
  caller key or IP plus counts, in the function instance's memory; they
  disappear when the instance recycles.

`GET /api/version` reports these as `retention` (`artifacts:
"in_memory_ttl_only"`).

Expect 6–9 s for a trivial compile and run and 15–18 s once the managed-string
header is involved: Clang and LLD are instantiated per request, which is the
largest single cost on this surface.

## Run it locally

```sh
node --test website/tests/api-serverless.test.mjs   # the whole surface, real compiles
```

The tests start a plain `node:http` server around the same handler Vercel runs
(`api/_lib/handler.js`), so what they prove is what ships.

## Deploy

```sh
vercel deploy --prod
```

The functions read the WebAssembly bundle from `website/playground/cplus-wasm/`
at runtime, and those assets are not statically imported, so they are listed in
`vercel.json` under `functions.*.includeFiles`. Dropping that entry deploys
functions that fail on their first request with a missing asset.

Node 22 or newer is required: the pipeline uses WebAssembly exception handling
for `setjmp`/`longjmp`.
