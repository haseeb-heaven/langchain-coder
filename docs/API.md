# C+ compiler APIs

C+ has three programmatic surfaces. They run in different places on different
engines, so pick deliberately:

| Surface | Where it runs | Guide |
| --- | --- | --- |
| **Browser API** — `window.CPlusCompiler` | **In the page, on the published site.** The [playground](https://haseeb-heaven.github.io/c-plus/playground/) compiles and runs C+ as WebAssembly in your browser; any script on that origin can call the same object. | **[BROWSER-API.md](BROWSER-API.md)** — start here if you want to compile C+ from the web |
| **Hosted API** — `/api` | **A public deployment, no setup:** `https://cplus-api.vercel.app`. Vercel functions running the WebAssembly compiler, the same engine the playground uses but on the server rather than in your tab. | **[`api/README.md`](../api/README.md)** — start here if you want an HTTP endpoint today |
| **Native HTTP API** — `/v1` | **A self-hosted service you run yourself**, from [`services/api/`](../services/api/README.md). It needs a machine with the real `c+` toolchain; there is no public `/v1` endpoint, and none is hosted on GitHub Pages. | This page |

The rest of this page documents the `/v1` HTTP service: it exposes the C+
toolchain over HTTP so an IDE, a CI job, a web front end or a coding agent can
check, compile and run C+ without invoking an ad hoc shell command. Everything
below assumes you started it yourself — the `curl` examples target
`http://127.0.0.1:8080`, your own machine, never a website.

If you do not want to run anything, the hosted `/api` deployment answers
`version`, `health`, `check`, `compile` and `run` in the vocabulary of §3.

### Two HTTP surfaces, and the one field that tells them apart

`memory_safety_checked` is the honest answer to "did the full compiler look at
this program". It is `true` only for the self-hosted native service.

| | Hosted `/api` — `https://cplus-api.vercel.app` | Self-hosted `/v1` |
| --- | --- | --- |
| Engine | WebAssembly: lowering frontend, Clang wasm, wasm-ld, WASI | the native `c+` toolchain |
| `safety.memory_safety_checked` | **`false`** | **`true`** |
| Static bounds, non-null, RAII lowering | yes | yes |
| Native AST ownership analysis | **no** | yes |
| A submitted program's filesystem / network | **denied** — no preopened directory, in-memory FS, no socket calls | not isolated / enabled, and reported as such per run |
| Per-request bounds | source 1 MiB, body 1.25 MiB, stdin 64 KiB, output 64 KiB, guest memory 64 MiB (hard), compile 20 s, run 25 s (wall-clock worker termination; CPU time is not separately bounded) | wall/cpu/file-size/output rlimits, 2 concurrent jobs |
| Abuse controls | 10 requests/60 s and 100/UTC day per caller (key, or client IP when unauthenticated), in instance memory | bearer keys required for any non-loopback bind, 2 concurrent jobs |
| Who runs it | Vercel functions, public URL, no setup | you, on your own machine |
| Authentication | bearer keys when `CPLUS_API_KEYS` is set; without it `auth: "none"` and the compiler is public | keys required for any non-loopback bind |
| Latency | 6–9 s for a trivial compile and run, 15–18 s with the managed-string header | sub-second to a few seconds |

Both are documented as they behave. A `PASS` from the hosted functions means
the lowering checks found nothing and Clang accepted the lowered C; it is never
a claim that the ownership analysis ran. See
[`api/README.md`](../api/README.md) for the hosted surface and §6 here for the
native service's own non-claims.

- **Contract of record:** [`docs/api/openapi.yaml`](api/openapi.yaml) (OpenAPI
  3.1). Every field, enum and status in this document comes from there; the
  contract wins if this page ever disagrees with it.
- **Implementation:** [`services/api/`](../services/api/README.md) — Node >= 20,
  `node:http` only, **zero dependencies**, not part of the CMake build. Every
  request compiles in a **child process**; the server process never compiles or
  executes anything itself.
- **Related:** [`ISOLATION_AND_THREAT_MODEL.md`](api/ISOLATION_AND_THREAT_MODEL.md)
  for the execution boundary, [`services/api/TESTING.md`](../services/api/TESTING.md)
  for the suite and its coverage.
- **Issue:** [#291](https://github.com/haseeb-heaven/c-plus/issues/291).

## 1. Endpoints

| Method | Path | What it does | Request body | Success | Failure statuses |
| --- | --- | --- | --- | --- | --- |
| `GET` | `/v1/version` | Reports the API version, the exact compiler that would serve a request, the resolved backend, and the targets/emit kinds/sanitizers/modes and execution policy this deployment offers | none | `200` `VersionInfo` | `503` |
| `GET` | `/v1/health` | Liveness and readiness: one entry per dependency (`toolchain`, `compile_workers`, `artifact_store`, `execution_sandbox`). The body, not the status code, carries the verdict | none | `200` `HealthInfo` | `503` |
| `POST` | `/v1/check` | Runs the C+ front end plus the backend's syntax-only pass (`c+ -fsyntax-only`). Diagnostics and a verdict, no artifact | `CheckRequest` (`source`, `options`; optional `target`, `limits`) | `200` `CheckResult` | `400`, `401`, `413`, `415`, `422`, `429`, `500`, `503`, `504` |
| `POST` | `/v1/compile` | Compiles the unit and returns diagnostics plus an artifact descriptor; textual emissions also come back inline when small enough | `CompileRequest` (`source`, `options`; optional `target`, `emit`, `limits`) | `200` `CompileResult` | `400`, `401`, `413`, `415`, `422`, `429`, `500`, `503`, `504` |
| `POST` | `/v1/run` | Compiles, then executes the produced binary in a bounded child process when the deployment allows it; otherwise reports `execution.status: NOT_RUN` | `RunRequest` (`source`, `options`; optional `target`, `limits`, `stdin`, `args`) | `200` `RunResult` | `400`, `401`, `403`, `413`, `415`, `422`, `429`, `500`, `503`, `504` |
| `GET` | `/v1/artifacts/{artifact_id}` | Downloads the bytes behind an id issued by `/v1/compile`. `artifact_id` is a 128-bit opaque capability, `^[0-9a-f]{32}$` | none | `200` bytes (+ `X-Artifact-Sha256`) | `401`, `404`, `410`, `429`, `500` |

Notes that matter in practice:

- `/v1/version` and `/v1/health` are unauthenticated; the `POST` endpoints
  require `Authorization: Bearer <key>` as soon as `CPLUS_API_KEYS` is set.
- A compile **verdict** is a `200`. `FAIL` is a successful API call. `4xx`/`5xx`
  are transport, shape or service problems and never carry a fabricated verdict.
- Beyond the contract, the reference service also answers `405` for a wrong
  method on a known path and `404` for an unknown path
  (`services/api/src/server.js`). Those are implementation behaviour, not part
  of the `openapi.yaml` path list.
- The reference deployment advertises `capabilities.targets: ["native_host"]`
  only. A `wasm32-wasi` request is answered `200` with
  `status: UNSUPPORTED`, `reason: target_unavailable`.

## 2. Compile options

`options` is required on every `POST`. It is a closed object
(`additionalProperties: false`): an unknown field is `422`, not an ignored one.
There is no field anywhere in the request that carries a raw command line or a
filesystem path — that is a security property of the contract.

| Option | Type / values | Default | What it does | Documented rejections |
| --- | --- | --- | --- | --- |
| `mode` | `safe`, `legacy_c` | `safe` (**required field**) | `safe` is C+ with checks; `legacy_c` is the compatibility escape hatch and is **not memory safe** (results are marked `safety.legacy_c: true`) | A value outside the enum is `422` |
| `opt` | `debug`, `release` | `debug` | Maps to `--debug`/`--release`. Safety checks stay enabled in both | Outside the enum: `422` |
| `strict` | boolean | `false` | STRICT mode: unverified operations are rejected instead of warned | `strict: true` **with** `mode: legacy_c` is `422` (`/options/strict`: "must be false when options.mode is legacy_c"). Non-boolean: `422` |
| `warnings_as_errors` | boolean | `true` | Warning policy, mapped to `--no-werror` when `false` (`-Werror` is already the default, so `true` adds no flag). **A diagnostic policy, not a safety gate**: a `PASS` under `false` means "no error-severity diagnostic was reported", never "the program is safe" — the downgraded warning is still in `diagnostics`, and the effective policy is echoed in `safety.warnings_as_errors` | `strict: true` **with** `warnings_as_errors: false` is `422` (`/options/warnings_as_errors`: "must be true when options.strict is true"). Non-boolean: `422`. In `mode: legacy_c` the value is accepted but has no effect, because that mode already does not promote warnings |
| `sanitizers` | array of `address`, `undefined`, `memory`, `thread`, `leak`, `cfi`, `integer`; `maxItems: 4`, unique | `[]` (none) | Mapped to `--sanitize=…`. On `compile`/`run` an explicit set is validated by compiling **and running a compiler-generated probe**, reported as `safety.sanitizer_probe_executed: true`. Always `false` on `check`, when the request reached no verdict (timeout, cancellation), or when it was refused before probing | A name outside the set is `422`; a sanitizer this host cannot build is `200` + `UNSUPPORTED` with `reason: sanitizer_unavailable_on_host` (never `FAIL`) |
| `auto_runtime` | boolean | `false` | Runtime safety violations become catchable C+ exceptions inside `try`/`catch` (`--auto-runtime`) | Non-boolean: `422` |
| `defines` | array of `NAME` or `NAME=VALUE`, `maxItems: 64`, pattern `^[A-Za-z_][A-Za-z0-9_]*(=[A-Za-z0-9_.+-]+)?$` | `[]` | Preprocessor definitions, passed as `-D…` | A leading `-`, whitespace, `/` or `@` is `422` at `/options/defines/<index>` — so `-include evil.h` cannot become a backend flag |
| `emit` | `executable`, `object`, `lowered_c`, `assembly` | `executable` | **`/v1/compile` only.** What to produce: `executable`/`object` are binary artifacts, `lowered_c`/`assembly` are textual and may also arrive inline as `artifact.inline_text` | Sent to `check` or `run`: `422` ("not accepted by this endpoint"). Outside the enum: `422` |

Two adjacent tables that are easy to confuse:

- `limits` (`wall_time_ms` 100–10000, `cpu_time_ms` 100–10000, `memory_mb`
  16–512, `process_count` 1–64, `output_bytes` 1024–1048576) — a request
  envelope, echoed back in `limits_applied` and enforced on the executed
  program (see [§4](#4-execution-and-what-its-limits-do-not-prove)). Defaults:
  4000 ms, 2000 ms, 256 MiB, 32 processes, 64 KiB. Each names a distinct stop in
  `execution.limit_kind`; `capabilities.execution.enforced_limits` says which
  ones this deployment enforces.
- `target` (`native_host`, `wasm32-wasi`) — a compilation target, not a flag.

## 3. Outcome vocabulary

A compile result's `status` is exactly one of four values. They are not
interchangeable, and a client must not fold them together:

| Status | Meaning | `reason` | `artifact` |
| --- | --- | --- | --- |
| `PASS` | The requested analysis completed and reported no errors | `null` | present on `/v1/compile` |
| `FAIL` | The toolchain produced at least one `error`/`fatal` diagnostic **for the submitted program** | `null` | `null` |
| `UNSUPPORTED` | The request was valid but this build, target or host cannot answer it — an unavailable sanitizer, an unavailable target, a flag combination the toolchain documents as rejected. **No claim is made about the program** | e.g. `sanitizer_unavailable_on_host`, `target_unavailable`, `documented_flag_conflict` | `null` |
| `UNKNOWN` | The toolchain could not reach a verdict: analysis budget exhausted, analyzer crash, interrupted worker, or an exit code with no reportable diagnostic | e.g. `analysis_budget_exhausted`, `analyzer_crashed`, `verdict_not_reported` | `null` |

`UNKNOWN` must never be rendered or treated as `PASS`, and an infrastructure
failure is not an outcome at all — it is a `5xx` `application/problem+json` with
`retryable`, never a fabricated verdict.

A run's `execution.status` is reported separately, in the same response:

| Execution status | Meaning |
| --- | --- |
| `EXITED` | The program ran to completion. Both 0 and non-zero exits are `EXITED`; read `exit_code` |
| `SIGNALED` | It died from a signal inside the boundary (`signal`, e.g. `SIGSEGV`) |
| `TIMEOUT` | The wall clock stopped it (`timed_out_at_ms`) |
| `RESOURCE_EXCEEDED` | A limit stopped it. `limit_kind` names which: `cpu_time` (the kernel), `memory` (the resident sampler), `process_count` (the process-group sampler), `output_bytes` (this service), `file_size` (the kernel) |
| `CANCELLED` | The caller disconnected and the worker was killed |
| `SANDBOX_ERROR` | In the contract's enum for a sandbox failure; the stage-1 service never emits it |
| `NOT_RUN` | Nothing ran. `reason` says why: `compile_failed`, `native_execution_disabled`, `target_not_runnable` |

**Why a verdict is never inferred from an exit code.** `c+` uses the same small
integers for different failures, a driver refusal and a rejected program both
look like exit 1, and a killed process has no exit code at all. So
`services/api/src/pipeline.js` classifies in this order: cancellation and
timeouts first (as non-verdicts), then driver-level capability refusals (as
`UNSUPPORTED`), then — only if a **located** diagnostic exists — `FAIL`. Exit 0
additionally has to be corroborated: `c+ -fsyntax-only` reports success with a
`check: <file> ok` line, and exit 0 without it is reported `UNKNOWN` with
`reason: verdict_not_reported` rather than being taken as a pass. On a
`/v1/run`, the compile verdict is decided first and separately, so a `FAIL`
compile yields `execution.status: NOT_RUN` and can never be confused with a
program that ran and failed at runtime.

## 4. Running it locally

This service is **self-hosted**: you run it on the machine that should do the
compiling, and clients reach it over the network you expose it on. Nothing in
this repository hosts it for you — GitHub Pages serves `website/`, which has no
`/v1` route.

Node >= 20, no install step. Point the service at a `c+` binary — either
`build/c+` in the checkout (the default when it exists) or an absolute path:

```sh
# optional: build the toolchain first (one heavy build at a time on the reference host)
nice -n 10 cmake --build build --target c+ --parallel 2

CPLUS_API_TOOLCHAIN="$PWD/build/c+" \
CPLUS_API_PORT=8080 \
node services/api/bin/cplus-api.js
```

```
cplus-api listening on http://127.0.0.1:8080 (auth: dev)
toolchain: /path/to/c-plus/build/c+
```

| Variable | Default | Effect |
| --- | --- | --- |
| `CPLUS_API_TOOLCHAIN` | `build/c+` if present, else `c+` on `PATH` | Which compiler binary serves requests |
| `CPLUS_API_PORT` | `8080` | Listening port |
| `CPLUS_API_HOST` | `127.0.0.1` | Bind address. Non-loopback requires `CPLUS_API_KEYS`, and the service refuses to start without it |
| `CPLUS_API_EXECUTION` | `sandboxed` on Linux when the sandbox probe passes; otherwise `local` on loopback dev; `disabled` when keys are set | `sandboxed` executes `/v1/run` under the Linux sandbox (user/mount/net/pid/ipc/uts namespaces, seccomp, non-root identity, private workspace); `local` is the unsandboxed bounded child process and is allowed only on loopback; `disabled` compiles only and returns `NOT_RUN` |
| `CPLUS_API_SANDBOX` | `<service>/bin/cplus-sandbox` | Path to the Linux sandbox launcher; its `--probe` decides whether `sandboxed` mode is available |
| `CPLUS_API_SANDBOX_SECCOMP` | `denylist` | `denylist` (default) or `allowlist`. The allowlist is the evaluated minimal-syscall mode; it rejects benign calls outside its list, so it is opt-in |
| `CPLUS_API_SANDBOX_CGROUP` | unset | Path to a delegated cgroup v2 directory; when set, the launcher applies kernel `memory.max`, `pids.max` and `cpu.max` quotas and reports `cgroup: v2_delegated`. When unset it reports `rlimit_fallback`. A configured path that cannot be used fails closed |
| `CPLUS_API_KEYS` | unset (dev mode) | Comma-separated bearer keys. Setting it, or binding off loopback, turns the dev-mode defaults off |
| `CPLUS_API_MAX_JOBS` | `2` | Compile workers admitted at once (each is a child process) |
| `CPLUS_API_ARTIFACT_TTL_SECONDS` | `600` | Artifact lifetime before `410` |
| `CPLUS_API_COMPILE_MEMORY_MB` | `4096` | Address-space ceiling for the compile worker (and for a run whose request asks for no sanitizer). A sanitized build is exempt: its runtime reserves a shadow address space of its own |
| `CPLUS_API_SAMPLE_INTERVAL_MS` | `50` | How often the executed program's process group is sampled for resident memory and live process count |

**What execution isolation is and is not.** On Linux, where the sandbox helper
passes its probe, a run is executed by an OS-enforced sandbox: unprivileged user
namespace mapping the service uid to 65534, private mount/network/PID/IPC/UTS
namespaces, a tmpfs root that contains only the private workspace plus read-only
loader libraries and device nodes, a seccomp denylist for network and escape
syscalls (or the opt-in minimal allowlist), `no_new_privs`, no capabilities and
kernel rlimits. Where a delegated cgroup v2 directory is configured it also
applies kernel memory, pids and cpu quotas; otherwise it uses the rlimit and
sampler fallback. Every response reports `execution.isolation:
linux_userns_mountns_netns_seccomp_rlimits`, `execution.sandbox.filesystem:
private_workspace`, `execution.sandbox.network: denied`,
`execution.sandbox.seccomp: deny_list|allow_list`,
`execution.sandbox.cgroup: rlimit_fallback|v2_delegated`, the namespaces and
identity in `execution.sandbox`. A sandboxed run is accepted only after the
helper writes its ready marker to the status pipe; a missing marker or any
error line is `NOT_RUN` / `sandbox_setup_failed`.

Elsewhere the service may run its bounded child-process mode, and then it says
so: `capabilities.execution.native: bounded_child_process`,
`execution.isolation: process_group_rlimits`, `filesystem: not_isolated`,
`network: enabled`. That mode is never labelled `sandboxed` and is refused on a
non-loopback bind. A deployment can also be `disabled`, which compiles only.

Which limits are *enforced* is reported per deployment in
`capabilities.execution.enforced_limits` (`unenforced_limits` is empty) and per
run in `execution.sandbox.rlimits`, which lists the kernel limits this host
applied. Wall clock and captured output are enforced by the service; on Linux
`RLIMIT_CPU`, `RLIMIT_AS`, `RLIMIT_FSIZE`, `RLIMIT_CORE` and `RLIMIT_NPROC` are
set by the sandbox launcher, and resident memory and live process count are
also sampled so the response can name the limit that fired (`RESOURCE_EXCEEDED`,
`limit_kind: memory|process_count`, measured `peak_memory_kb`). The cost is a
miss window of one sampling interval; on Linux the `RLIMIT_AS` backstop at four
times the memory budget bounds it. See
[`ISOLATION_AND_THREAT_MODEL.md`](api/ISOLATION_AND_THREAT_MODEL.md) §5.3.

## 5. Testing every endpoint

Every command below talks to the service **you started in §4, on your own
machine**, at `http://127.0.0.1:8080`. There is no public `/v1` endpoint to
point them at: `127.0.0.1` is loopback, the docs site is static files, and
nothing here runs against `haseeb-heaven.github.io`. If a command in this
section fails with a connection error, the service is not running yet — start it
as shown in §4. (`jq` is optional; the JSON is shown pretty-printed so the shape
is visible.)

If you want the same checks without starting anything, the hosted deployment at
`https://cplus-api.vercel.app` answers the equivalents on `/api` — see
[`api/README.md`](../api/README.md) for the exact `curl` commands and what it
does differently.

Every field name, nesting level and enum below is taken from
[`openapi.yaml`](api/openapi.yaml) and from `services/api/src/*.js`.

Each example carries one of two labels, so you can tell what was real:

- **Observed live** — the response that came back from a running service on
  `alpha-version`, for that exact command.
- **Shape-only** — the field is present and correctly typed, but the value is a
  sample: request ids, artifact ids, byte counts, timings, uptime, and the
  compiler's own diagnostic text all differ on your machine. Read those as "this
  field is populated with this kind of value", never as a measurement.

### 5.1 `GET /v1/health`

```bash
curl -s http://127.0.0.1:8080/v1/health
```

**Observed live:** `200`, `status: ok`, and the four check names
(`toolchain`, `compile_workers`, `artifact_store`, `execution_sandbox`) with
`execution_sandbox` reporting `ok` for the Linux sandbox or `degraded` for the
unsandboxed local mode (`unavailable` when execution is disabled). **Shape-only:**
`uptime_seconds`, the `queue` counters and the numbers inside
`compile_workers.detail`.

```json
{
  "status": "ok",
  "checks": [
    { "name": "toolchain", "status": "ok" },
    { "name": "compile_workers", "status": "ok", "detail": "0/2 busy, 0 queued" },
    { "name": "artifact_store", "status": "ok" },
    { "name": "execution_sandbox", "status": "ok", "detail": "Linux user/mount/net/pid/ipc/uts namespaces, seccomp syscall denylist, non-root identity, private workspace, read-only runtime libraries, rlimits and sampled memory/process/output/wall limits" }
  ],
  "queue": { "depth": 0, "oldest_wait_ms": 0 },
  "uptime_seconds": 12,
  "api_version": "1.0.0"
}
```

Proves the service started, found a usable `c+`, and can write artifacts. On a
host without the Linux sandbox `execution_sandbox` reports `degraded` with the
unsandboxed wording; that does not make compilation unusable, and only an
`unavailable` non-execution check flips the top-level status.

### 5.2 `GET /v1/version`

```bash
curl -s http://127.0.0.1:8080/v1/version
```

**Observed live:** `200` with `api`, `compiler`, `capabilities` and `limits`
present. **Shape-only:** every version string and number inside them — the
sanitizer list, the limit maxima and the `execution` policy come from the binary
and the deployment that answer, so read them from your own response.

```json
{
  "api": { "version": "1.0.0", "prefix": "/v1" },
  "compiler": {
    "compiler": { "version": "C+ 0.5.0-alpha", "language_version": "C+ 0.5.0-alpha", "git_sha": null, "build_id": null },
    "backend": { "family": "clang", "version": null, "sanitizer_runtime": null },
    "frontend": { "id": "native_cplus", "parity": "full_safety_analysis" },
    "api_version": "1.0.0"
  },
  "capabilities": {
    "targets": ["native_host"],
    "emit_kinds": ["executable", "object", "lowered_c", "assembly"],
    "sanitizers": ["address", "undefined", "…"],
    "modes": ["safe", "legacy_c"],
    "optimizations": ["debug", "release"],
    "execution": {
      "runnable_targets": ["native_host"],
      "native": "sandboxed",
      "isolation": "linux_userns_mountns_netns_seccomp_rlimits",
      "enforced_limits": ["wall_time_ms", "cpu_time_ms", "memory_mb", "process_count", "output_bytes", "file_size", "core"],
      "unenforced_limits": []
    }
  },
  "limits": {
    "source_bytes": 1048576,
    "stdin_bytes": 65536,
    "max_limits": { "wall_time_ms": 10000, "cpu_time_ms": 10000, "memory_mb": 512, "process_count": 64, "output_bytes": 1048576 },
    "artifact_ttl_seconds": 600
  },
  "features": ["artifact_download"]
}
```

Proves which compiler would answer, and lets a client decide *before* sending a
request whether the target or sanitizer it needs is available here. The
`sanitizers` list is read from `c+ --print-sanitizers`, cached for 60 s.

### 5.3 `POST /v1/check` — a valid program (`PASS`)

```bash
curl -s -X POST http://127.0.0.1:8080/v1/check -H 'content-type: application/json' \
  -d '{"source":{"content":"#include <stdio.h>\nint main(void){printf(\"ok\\n\");return 0;}","filename":"main.cp"},"options":{"mode":"safe"}}'
```

**Observed live:** `200` and `status: PASS` for this source.
**Shape-only:** `request_id`, the `timing` block, and the `limits_applied`
values (`cpu_time_ms` is `null` because no CPU budget was requested).

```json
{
  "request_id": "req_…",
  "api_version": "1.0.0",
  "status": "PASS",
  "reason": null,
  "diagnostics": [],
  "diagnostics_truncated": false,
  "diagnostics_omitted": 0,
  "backend_log": "",
  "backend_log_truncated": false,
  "safety": { "memory_safety_checked": true, "legacy_c": false, "strict": false, "warnings_as_errors": true, "limits_only": false, "sanitizer_probe_executed": false },
  "artifact": null,
  "toolchain": { "…": "as in /v1/version" },
  "limits_applied": { "wall_time_ms": 4000, "cpu_time_ms": 2000, "memory_mb": 256, "process_count": 32, "output_bytes": 65536, "clamped": false },
  "timing": { "queue_ms": 1, "analysis_ms": 140, "backend_ms": null, "execution_ms": null, "total_ms": 141 }
}
```

Proves the full C+ front end ran (not just a parse): `safety.memory_safety_checked`
is `true` only when the native analysis actually ran on a `safe`/`native_host`
request. `filename` is optional and defaults to `main.cp`.

### 5.4 `POST /v1/check` — a broken program (`FAIL`, still HTTP 200)

```bash
curl -s -X POST http://127.0.0.1:8080/v1/check -H 'content-type: application/json' \
  -d '{"source":{"content":"int main(void){ int x = ; return 0; }","filename":"main.cp"},"options":{"mode":"safe"}}'
```

**Observed live:** `200` and `status: FAIL` with a located diagnostic for this
source. **Shape-only:** the diagnostic's `message`, `line` and `column`, and the
`backend_log` text — those are whatever the toolchain reports for the source you
send.

```json
{
  "request_id": "req_…",
  "api_version": "1.0.0",
  "status": "FAIL",
  "reason": null,
  "diagnostics": [
    {
      "severity": "error",
      "code": null,
      "message": "…",
      "file": "main.cp",
      "line": 1,
      "column": 25,
      "help": null,
      "origin": "backend",
      "notes": []
    }
  ],
  "diagnostics_truncated": false,
  "diagnostics_omitted": 0,
  "backend_log": "main.cp:1:25: error: …\n",
  "backend_log_truncated": false,
  "safety": { "memory_safety_checked": true, "legacy_c": false, "strict": false, "warnings_as_errors": true, "limits_only": false, "sanitizer_probe_executed": false },
  "artifact": null,
  "toolchain": { "…": "as in /v1/version" },
  "limits_applied": { "…": "as in 5.3" },
  "timing": { "…": "as in 5.3" }
}
```

Proves that a rejection is a *successful* API call: HTTP `200`, `status: FAIL`,
at least one `error` diagnostic with a real file/line/column, and
`artifact: null` (the `main.cp:1:25` above is illustrative — the message, line
and column are whatever the toolchain reports for the source you send). Which
stage spoke is visible in the diagnostic: a C+ rejection carries a `CPLUS-…`
category in `code` with `origin: cplus_frontend`, while a rejection raised by the
lowered-C compile is `origin: backend` with `code: null`. Anything the parser
cannot attribute is kept verbatim in `backend_log` rather than guessed at. A
program the C+ front end rejects never reaches the backend, so `main.cp` in
`diagnostics[].file` and `backend_log` empty is the normal shape for that case.

### 5.5 `POST /v1/compile` — then download the artifact

```bash
curl -s -X POST http://127.0.0.1:8080/v1/compile -H 'content-type: application/json' \
  -d '{"source":{"content":"#include <stdio.h>\nint main(void){printf(\"ok\\n\");return 0;}","filename":"main.cp"},"options":{"mode":"safe"},"emit":"executable"}'
```

**Observed live:** `200`, `status: PASS`, and `artifact.artifact_id` plus
`artifact.sha256` populated. **Shape-only:** `size_bytes`, the two timestamps, and
the id itself.

```json
{
  "request_id": "req_…",
  "status": "PASS",
  "reason": null,
  "diagnostics": [],
  "safety": { "…": "as in 5.3" },
  "artifact": {
    "artifact_id": "<artifact_id>",
    "kind": "executable",
    "media_type": "application/octet-stream",
    "size_bytes": 48216,
    "sha256": "…64 hex…",
    "target": "native_host",
    "created_at": "2026-12-23T04:12:33.000Z",
    "expires_at": "2026-12-23T04:22:33.000Z",
    "inline_text": null,
    "truncated": false
  },
  "toolchain": { "…": "as in /v1/version" },
  "limits_applied": { "…": "as in 5.3" },
  "timing": { "…": "as in 5.3" }
}
```

```bash
curl -s -D- -o prog http://127.0.0.1:8080/v1/artifacts/<artifact_id> -w '%{http_code}\n'
./prog          # runs the downloaded executable
```

Proves artifact production, the capability id, and the digest contract: the
download's `X-Artifact-Sha256` header must equal `artifact.sha256`. The id is a
128-bit random capability — the only way to reach the bytes — and it expires
(`410`) after `limits.artifact_ttl_seconds`. `emit: "lowered_c"` returns the
lowered C both as an artifact (`text/x-c`) and inline in `artifact.inline_text`
when it fits in 16 KiB.

### 5.6 `POST /v1/run` — with stdin

```bash
curl -s -X POST http://127.0.0.1:8080/v1/run -H 'content-type: application/json' \
  -d '{"source":{"content":"#include <stdio.h>\nint main(void){int a=0,b=0;scanf(\"%d %d\",&a,&b);printf(\"sum=%d\\n\",a+b);return 0;}","filename":"main.cp"},"options":{"mode":"safe"},"stdin":"21 21\n"}'
```

Expected, inside the same `200` response:

**Observed live:** `compile.status: PASS`, `execution.status: EXITED`,
`exit_code: 0`, and `stdout` exactly `"sum=42\n"`. **Shape-only:** `request_id`,
`wall_time_ms`, and the `timing` block.

```json
{
  "request_id": "req_…",
  "api_version": "1.0.0",
  "compile": { "status": "PASS", "artifact": { "artifact_id": "<artifact_id>", "…": "…" }, "…": "…" },
  "execution": {
    "status": "EXITED",
    "reason": null,
    "exit_code": 0,
    "signal": null,
    "timed_out_at_ms": null,
    "limit_kind": null,
    "stdout": "sum=42\n",
    "stderr": "",
    "stdout_truncated": false,
    "stderr_truncated": false,
    "cpu_time_ms": null,
    "wall_time_ms": 3,
    "peak_memory_kb": 1536,
    "isolation": "linux_userns_mountns_netns_seccomp_rlimits",
    "sandbox": {
      "network": "denied",
      "filesystem": "private_workspace",
      "ambient_env": "none",
      "rlimits": ["core", "cpu_time", "address_space", "process_count", "file_size"],
      "process_group": "isolated",
      "namespaces": ["user", "mount", "net", "pid", "ipc", "uts"],
      "seccomp": "deny_list",
      "cgroup": "rlimit_fallback",
      "identity": "unprivileged_uid_65534",
      "runtime_libraries": "read_only"
    }
  },
  "toolchain": { "…": "as in /v1/version" },
  "limits_applied": { "…": "as in 5.3" },
  "timing": { "…": "…" }
}
```

Proves end to end that the submitted program really ran: stdin was delivered,
the program's own stdout was captured byte for byte (`"sum=42\n"`), and the exit
code is separate from the compile verdict. `args: ["a", "b"]` works the same way
(max 16 entries, each passed as a distinct argv element, never through a shell).
With `CPLUS_API_EXECUTION=disabled` the identical request returns
`execution.status: NOT_RUN`, `reason: native_execution_disabled`, empty
stdout/stderr and `isolation: none_compile_only`.

### 5.7 Error paths

Each of these is a shape or transport problem, never a statement about the
program. **Shape-only**, and pinned rather than sampled: every status below is
asserted by a suite in `services/api/test/` (see §5.8) and produced by
`services/api/src/server.js`.

| Test | Command | Expect |
| --- | --- | --- |
| Bad JSON | `curl -s -o- -w '\n%{http_code}\n' -X POST localhost:8080/v1/check -H 'content-type: application/json' -d '{'` | `400`, `type: urn:cplus:problem:invalid-json` |
| Unknown route | `curl -s localhost:8080/v1/nope` | `404`, `urn:cplus:problem:not-found` |
| Wrong method | `curl -s localhost:8080/v1/check` | `405` (implementation behaviour) |
| Oversized source | `curl -s -X POST localhost:8080/v1/check -H 'content-type: application/json' -d "{\"source\":{\"content\":\"$(head -c 2000000 /dev/zero \| tr '\0' 'x')\"},\"options\":{\"mode\":\"safe\"}}"` | `413`, `urn:cplus:problem:payload-too-large`, `errors[].location: /source/content` |
| Wrong content type | `curl -s -X POST localhost:8080/v1/check -H 'content-type: text/plain' -d '{}'` | `415`, `urn:cplus:problem:unsupported-media-type` |
| `strict` + `legacy_c` | `curl -s -X POST localhost:8080/v1/check -H 'content-type: application/json' -d '{"source":{"content":"int main(void){return 0;}"},"options":{"mode":"legacy_c","strict":true}}'` | `422`, `errors[]` contains `location: /options/strict` |
| `strict` + `warnings_as_errors: false` | `curl -s -X POST localhost:8080/v1/check -H 'content-type: application/json' -d '{"source":{"content":"int main(void){return 0;}"},"options":{"mode":"safe","strict":true,"warnings_as_errors":false}}'` | `422`, `errors[]` contains `location: /options/warnings_as_errors` (STRICT rejects unverified operations as errors regardless, so the opt-out cannot take effect) |
| Unknown field | add `"flags":["-O3"]` to any body | `422`, `errors[].location: /flags` |
| Path traversal in `filename` | `"filename":"../../etc/passwd"` | `422`, `errors[].location: /source/filename` |
| Missing / wrong bearer key (with `CPLUS_API_KEYS=test-key`) | omit the header, then send `authorization: Bearer nope` | `401`, `urn:cplus:problem:unauthenticated` both times |
| Rate / concurrency limit | fire more than `4 × CPLUS_API_MAX_JOBS` requests without waiting (admission counts queued work too) | `429`, `urn:cplus:problem:rate-limited`, `Retry-After: 1` |
| Unknown artifact id | `curl -s localhost:8080/v1/artifacts/0123456789abcdef0123456789abcdef` | `404`, `urn:cplus:problem:artifact-not-found`. An expired id is `410` and deliberately indistinguishable in shape from one that never existed |

### 5.8 What the automated suite pins

`services/api/test/` covers the paths above (`npm test` from `services/api/`,
which needs `build/c+` or `CPLUS_API_TOOLCHAIN`):

| Suite | Pins |
| --- | --- |
| `test/e2e.test.mjs` | The deployed `bin/cplus-api.js` over real HTTP: every endpoint, real compiles, artifact download and hash, unknown/malformed artifact ids as `404` never `500`, the `/v1/health` shape including `execution_sandbox: degraded` with the not-denied wording, and `X-Request-Id` echoed when well formed (`400` `invalid-request-id` when not) |
| `test/contract.test.mjs` | Contract conformance: `422` for unknown fields, traversal, `strict`+`legacy_c`, `defines` injection; `400`/`415`/`413`/`404`/`405` transport errors; `401` with and without a valid key; `UNSUPPORTED` for an unavailable sanitizer; `200`+`NOT_RUN` with execution off (asserted with a marker file that must not exist); every response captured to `test/.out` for `check_responses.py` |
| `test/service.test.mjs` | Service and server in process: `404` for artifacts, the `429` admission gate counting queued work and releasing every slot, `401`, `415` |
| `test/branches.test.mjs` | Module decisions: the `413` field pointers for `/source/content` and `/stdin`, limit clamping, argument building, stream caps |
| `test/unit.test.mjs` | Problem-document statuses and slugs (`400/401/404/413/415/422/429`), an oversized chunked body with no declared length as `413` |
| `test/check_responses.py` | Captured responses still validate against `openapi.yaml` (`SKIP` without PyYAML + jsonschema) |
| `docs/api/validate_contract.py` | The contract's own invariants and its worked examples |

The run in `services/api/TESTING.md` is 148 tests, 147 pass, 1 skipped, 0 fail,
with 100 % line coverage of `src/**`.

## 6. Known divergences and non-claims

Stated so a reader does not infer a guarantee the code does not enforce:

- **Native execution is sandboxed only on Linux with the helper.** On Linux the
  sandbox launcher enforces filesystem, network, PID, process, identity and
  syscall boundaries reported per run in `execution.sandbox`. On macOS there is
  no such boundary: the local child-process mode is bounded by rlimits and
  sampling only, is allowed only on loopback, is reported as
  `bounded_child_process` and `filesystem: not_isolated` /
  `network: enabled`, and is refused on a non-loopback bind.
- **Memory and process count are sampled as well as limited.** On Linux
  `RLIMIT_AS` (four times the memory budget) and `RLIMIT_NPROC` bound bursts;
  the sampler attributes the stop. On macOS `RLIMIT_AS` does not exist and
  `RLIMIT_NPROC` is per user, so the sampler is the bound and the overshoot can
  be larger. In both modes the response reports the `peak_memory_kb` it measured
  rather than claiming the budget was never crossed.
- **In the unsandboxed local mode there is no filesystem or network isolation.**
  The program can read and write anything the service user can and reach the
  network; responses say so. The Linux sandbox is the supported way to execute
  untrusted code.
- **The compile worker has no kernel sandbox.** A memory-safety bug in the C++
  front end fed attacker input is contained by a process boundary and a
  per-request temp directory, not by seccomp or a VM.
- **The seccomp filter is a denylist by default, not a certified minimal
  allowlist.** The opt-in allowlist (`CPLUS_API_SANDBOX_SECCOMP=allowlist`,
  reported as `seccomp: allow_list`) is tested to run ordinary C+ programs and
  still deny the escape fixtures, but it also denies benign syscalls such as
  `statfs` that the denylist permits. Both modes share the host kernel; neither
  is an independent security certification.
- **Cgroup v2 quotas are opt-in.** Without a delegated writable cgroup directory
  the sandbox uses rlimits plus the sampler (`cgroup: rlimit_fallback`); the
  CI runner has no delegated cgroup, so the fallback is what CI exercises. On a
  platform with delegation, setting `CPLUS_API_SANDBOX_CGROUP` enables kernel
  `memory.max`, `pids.max` and `cpu.max`; an unusable configured path fails
  closed instead of silently falling back.
- **The compile worker's limits are its own, not the request's.** It gets the
  request's wall budget as a per-process `RLIMIT_CPU` ceiling, a fixed 4 MiB
  `RLIMIT_FSIZE`, `RLIMIT_CORE=0`, and an address-space ceiling from
  `CPLUS_API_COMPILE_MEMORY_MB`. Those are ceilings on the compiler, not
  promises about `limits.memory_mb`, which applies to the executed program. A
  compile that runs out of the wall budget is a `200` with `status: UNKNOWN`,
  `reason: analysis_budget_exhausted`; the contract's `504` is not produced by
  this stage.
- **Rate limiting is a per-process concurrency gate**, not a per-tenant quota.
- **The hosted `/api` deployment is not this service.** It runs the WebAssembly
  lowering path, so `safety.memory_safety_checked` is always `false` there: the
  static bounds, non-null, RAII and token-level lifetime/escape/borrow checks
  run, the native AST ownership analysis does not. Its toolchain identity names that front end as
  `wasm_frontend_llvm_free` / `reduced_lowering_only`, and its fixed compiler
  flags pass no `-Werror`, so `safety.warnings_as_errors` is `false` there. It
  also takes no compiler flags (`options.strict`, `opt`, `sanitizers`, `defines`
  are rejected with `422`) and supports `mode: "safe"` only. In exchange a
  submitted program is denied the host filesystem and sockets by WASI, which the
  native path cannot claim.
- **A sanitizer probe executes a compiler-generated program.** Never submitted
  source, but `safety.sanitizer_probe_executed` is how a caller tells an
  execution-free compile from one that started it.
