import { createHash, randomUUID } from "node:crypto";
import { readdirSync, statSync } from "node:fs";
import { ApiError, problems } from "../../services/api/src/problem.js";
import { LIMITS } from "../../services/api/src/config.js";
import {
  API_VERSION,
  COMPILE_BUDGET_MS,
  RUN_BUDGET_MS,
  SANDBOX,
  ISOLATION,
  ENFORCED_LIMITS,
  UNENFORCED_LIMITS,
  GUEST_MEMORY_MB,
  compileVerdict,
  executionBlock,
  limitsApplied,
  notRunBlock,
  timedOutBlock,
  toolchainIdentity,
  validateRequest,
} from "./contract.js";
import { getArtifact, putArtifact } from "./artifacts.js";
import { submit } from "./executor.js";
import { RETENTION, acquireJob, admit, hashIdentity, limitConfig, releaseJob } from "./limits.js";

const BUNDLE = new URL("../../website/playground/cplus-wasm/", import.meta.url);
const MAX_BODY_BYTES = LIMITS.source_bytes + 256 * 1024;
const ASSETS = [
  "sysroot.tar",
  "cplus-runtime.wasmobj",
  "mman-shim.wasmobj",
  "safelibs-shim.wasmobj",
  "datastack-tls.wasmobj",
  "vendor/browsercc/clang.wasm",
  "vendor/browsercc/lld.wasm",
];

/**
 * The lowering frontend's file name carries a cache-busting tag that a rebuild
 * bumps, so health discovers it instead of pinning a version that a rebuild
 * would leave behind.
 */
function frontendAsset() {
  try {
    const found = readdirSync(BUNDLE).find((name) => /^cplus-frontend\.v\d+\.wasm$/.test(name));
    if (found) return found;
  } catch {
    /* reported as a missing asset below */
  }
  return "cplus-frontend.wasm";
}

const CLIENT_ID = /^[A-Za-z0-9._-]{8,64}$/;
const OUTPUT_BYTES = LIMITS.max_limits.output_bytes.default;

function jsonHeaders(extra) {
  return {
    "content-type": "application/json; charset=utf-8",
    "cache-control": "no-store",
    "access-control-allow-origin": "*",
    ...extra,
  };
}

function send(status, body, requestId, extra = {}) {
  return {
    status,
    headers: jsonHeaders({ "x-request-id": requestId, ...extra }),
    body: JSON.stringify(body),
  };
}

function sendArtifact(found, requestId) {
  return {
    status: 200,
    headers: {
      "content-type": "application/wasm",
      "cache-control": "no-store",
      "access-control-allow-origin": "*",
      "content-length": String(found.bytes.length),
      "x-request-id": requestId,
      "x-artifact-sha256": found.sha256,
    },
    body: found.bytes,
  };
}

function sendHtml(html, requestId) {
  return {
    status: 200,
    headers: {
      "content-type": "text/html; charset=utf-8",
      "cache-control": "no-store",
      "access-control-allow-origin": "*",
      "x-request-id": requestId,
    },
    body: html,
  };
}

const LANDING_PATHS = new Set(["/", "/api", "/api/index"]);
const REPO_URL = "https://github.com/haseeb-heaven/c-plus";

function landingPage() {
  const endpoint = (method, path, description, curl) =>
    `<li><code>${method} ${path}</code> — ${description}<pre><code>${curl}</code></pre></li>`;
  const base = "https://cplus-api.vercel.app";
  const json = "content-type: application/json";
  const hello = `{"source":{"content":"#include &lt;stdio.h&gt;\\nint main(void){printf(\\"hello\\\\n\\");return 0;}\\n"}}`;
  const sum = `{"source":{"content":"#include &lt;stdio.h&gt;\\nint main(void){int a=0,b=0;scanf(\\"%d %d\\",&amp;a,&amp;b);printf(\\"sum=%d\\\\n\\",a+b);return 0;}\\n"},"stdin":"21 21\\n"}`;
  return `<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>C+ hosted API</title>
<style>body{font:16px/1.6 system-ui,sans-serif;max-width:46rem;margin:3rem auto;padding:0 1.25rem;color:#1b1f24}code,pre{font-family:ui-monospace,SFMono-Regular,Menlo,monospace}pre{background:#f4f6f8;padding:.75rem 1rem;border-radius:6px;overflow-x:auto}a{color:#0b5cad}</style>
</head>
<body>
<h1>C+ hosted API</h1>
<p>Serverless functions compiling and running C+ through the WebAssembly toolchain. Source and documentation: <a href="${REPO_URL}">${REPO_URL}</a> (<a href="${REPO_URL}/blob/develop/api/README.md">api/README.md</a>).</p>
<ul>
${endpoint("GET", "/api/version", "API version, engine, capabilities, limits, auth mode.", `curl -s ${base}/api/version`)}
${endpoint("GET", "/api/health", "Bundled assets the pipeline needs and the execution sandbox.", `curl -s ${base}/api/health`)}
${endpoint("POST", "/api/check", "Compile verdict and diagnostics.", `curl -s -X POST ${base}/api/check -H '${json}' -d '${hello}'`)}
${endpoint("POST", "/api/compile", "Compile verdict plus artifact metadata (kind, media type, size, sha256, retrieval id); add <code>\"inline_artifact\": true</code> to also return the bytes as base64.", `curl -s -X POST ${base}/api/compile -H '${json}' -d '${hello}'`)}
${endpoint("GET", "/api/artifacts/{artifact_id}", "Fetch the compiled module by the caller-bound id from <code>/api/compile</code>; stored in memory for a short TTL, so use <code>inline_artifact</code> when bytes must be guaranteed.", `curl -s ${base}/api/artifacts/&lt;artifact_id&gt;`)}
${endpoint("POST", "/api/run", "Compile, then run the module in WASI and return its output.", `curl -s -X POST ${base}/api/run -H '${json}' -d '${sum}'`)}
</ul>
<p>POST requests are rate-limited per caller within each warm function instance; see <a href="${REPO_URL}/blob/develop/api/README.md">api/README.md</a> for limits, the request contract and what those counters do not guarantee.</p>
</body>
</html>
`;
}

function sendProblem(error, requestId, extra = {}) {
  const headers = jsonHeaders({ "x-request-id": requestId, ...extra });
  if (error.retryAfterSeconds) headers["retry-after"] = String(error.retryAfterSeconds);
  return { status: error.status, headers: { ...headers, "content-type": "application/problem+json; charset=utf-8" }, body: JSON.stringify(error.toJSON(requestId)) };
}

export function requestId(supplied) {
  if (supplied === undefined) return `req_${randomUUID().replace(/-/g, "").slice(0, 26)}`;
  return CLIENT_ID.test(supplied) ? supplied : null;
}

/** Keys are optional: without them the deployment is public, and says so. */
function configuredKeys() {
  return (process.env.CPLUS_API_KEYS ?? "")
    .split(",")
    .map((key) => key.trim())
    .filter(Boolean);
}

function authMode() {
  return configuredKeys().length > 0 ? "keys" : "none";
}

/**
 * The caller a limit is charged to: the key's digest when keys are configured,
 * otherwise the client address the platform forwards. No other identity is
 * available to a stateless function, so unauthenticated traffic is keyed per
 * IP and a missing address shares one bucket.
 */
function caller(headers) {
  const keys = configuredKeys();
  if (keys.length > 0) {
    const match = /^Bearer\s+(.+)$/i.exec(headers.authorization ?? "");
    if (!match || !keys.includes(match[1].trim())) return null;
    return hashIdentity("key", match[1].trim());
  }
  const forwarded = String(headers["x-forwarded-for"] ?? "").split(",")[0].trim();
  const address = forwarded || String(headers["x-real-ip"] ?? "").trim() || "unknown";
  return hashIdentity("ip", address);
}

function versionBody() {
  const limits = limitConfig();
  const windowSeconds = Math.max(1, Math.round(limits.rateWindowMs / 1000));
  const storage = "warm_function_instance_memory";
  return {
    api: { version: API_VERSION, prefix: "/api" },
    compiler: toolchainIdentity(),
    capabilities: {
      targets: ["wasm32_wasi"],
      emit_kinds: ["wasm_module"],
      modes: ["safe"],
      artifacts: {
        default_inline: false,
        inline_opt_in_field: "inline_artifact",
        retrieval_endpoint: "/api/artifacts/{artifact_id}",
        store: "per_instance_memory",
        bound_to_caller: true,
        stateless:
          "stored artifacts live only in the function instance that compiled them and expire at artifact_ttl_seconds; a cold start or another instance returns 404, so ask for inline_artifact when the bytes must be guaranteed",
      },
      execution: {
        runnable_targets: ["wasm32_wasi"],
        isolation: ISOLATION,
        sandbox: { ...SANDBOX },
        enforced_limits: ENFORCED_LIMITS,
        unenforced_limits: UNENFORCED_LIMITS,
        time_budget_ms: RUN_BUDGET_MS,
        memory_mb: GUEST_MEMORY_MB,
      },
    },
    auth: authMode(),
    limits: {
      source_bytes: LIMITS.source_bytes,
      stdin_bytes: LIMITS.stdin_bytes,
      output_bytes: OUTPUT_BYTES,
      memory_mb: GUEST_MEMORY_MB,
      max_artifact_bytes: limits.maxArtifactBytes,
      max_inline_artifact_bytes: limits.inlineArtifactBytes,
      artifact_ttl_seconds: limits.artifactTtlSeconds,
      artifact_store_entries: limits.artifactStoreEntries,
      artifact_store_bytes: limits.artifactStoreBytes,
      max_body_bytes: MAX_BODY_BYTES,
    },
    rate_limit: {
      requests: limits.rateRequests,
      window_seconds: windowSeconds,
      scope: "per_api_key_or_client_ip",
      storage,
      scopes: {
        compile: { requests: limits.compileRequests, window_seconds: windowSeconds },
        run: { requests: limits.runRequests, window_seconds: windowSeconds },
      },
    },
    quota: {
      requests_per_day: limits.dailyQuota,
      reset: "utc_midnight",
      scope: "per_api_key_or_client_ip",
      storage,
    },
    concurrency: {
      max_concurrent_jobs: limits.maxConcurrentJobs,
      scope: "per_warm_function_instance",
    },
    retention: RETENTION,
  };
}

function healthBody() {
  const checks = [...ASSETS, frontendAsset()].map((name) => {
    try {
      const size = statSync(new URL(name, BUNDLE)).size;
      return { name: `asset:${name}`, status: "ok", detail: `${size} bytes` };
    } catch (error) {
      return { name: `asset:${name}`, status: "unavailable", detail: String(error.message ?? error) };
    }
  });
  checks.push({
    name: "execution_sandbox",
    status: "ok",
    detail: `WebAssembly under the WASI shim: no host filesystem, no sockets, output and input capped, guest memory capped at ${GUEST_MEMORY_MB} MiB`,
  });
  const blocking = checks.some((check) => check.status === "unavailable");
  return {
    status: blocking ? "unavailable" : "ok",
    checks,
    api_version: API_VERSION,
    runtime: `node ${process.version}`,
    uptime_seconds: Math.floor(process.uptime()),
  };
}

function parseBody(raw) {
  try {
    return JSON.parse(raw);
  } catch {
    throw problems.invalidJson("body must be a JSON object matching the request schema");
  }
}

function sha256(buffer) {
  return createHash("sha256").update(Buffer.from(buffer)).digest("hex");
}

/**
 * Artifact metadata is always returned; the bytes are not, unless the caller
 * opts in with `inline_artifact: true`. A module that is too large for the
 * inline limit is never truncated: the bytes are omitted and the reason and
 * real byte_length are reported. The retrieval handle is issued only when the
 * bounded per-instance store accepted the module.
 */
function artifactBlock(wasm, identity, inline) {
  const bytes = Buffer.from(wasm);
  const config = limitConfig();
  const block = {
    kind: "wasm_module",
    media_type: "application/wasm",
    byte_length: bytes.length,
    sha256: sha256(bytes),
    artifact_id: null,
    url: null,
    expires_at: null,
  };
  const stored = putArtifact(identity, bytes);
  if (stored) {
    block.artifact_id = stored.id;
    block.url = `/api/artifacts/${stored.id}`;
    block.expires_at = stored.expiresAt;
  } else {
    block.retrieval_unavailable_reason =
      bytes.length > config.maxArtifactBytes ? "artifact_exceeds_max_bytes" : "artifact_store_unavailable";
  }
  if (inline) {
    const fits = bytes.length <= config.inlineArtifactBytes;
    block.inline_base64 = fits ? bytes.toString("base64") : null;
    block.inline_truncated = false;
    if (!fits) {
      block.inline_omitted_reason = "artifact_exceeds_inline_limit";
      block.inline_limit_bytes = config.inlineArtifactBytes;
    }
  }
  return block;
}

/** The compile budget ran out: a verdict about the build, never about the program. */
function exhaustedVerdict() {
  const base = compileVerdict({ success: false, stderr: "" });
  return {
    ...base,
    status: "UNKNOWN",
    reason: "analysis_budget_exhausted",
    diagnostics: [],
    safety: { ...base.safety, limits_only: true },
  };
}

async function compileOnly(body, budgetMs) {
  const request = validateRequest(body);
  const started = Date.now();
  const reply = await submit({ action: "compile", source: request.content, filename: request.filename }, budgetMs);
  if (reply.timedOut) return { timedOut: true, request };
  const verdict = compileVerdict({
    success: reply.compile.success,
    stderr: reply.compile.stderr,
  });
  return { request, verdict, wasm: reply.wasm, elapsedMs: Date.now() - started };
}

async function runOnce(body) {
  const request = validateRequest(body);
  const started = Date.now();
  const reply = await submit(
    {
      action: "run",
      source: request.content,
      filename: request.filename,
      stdin: request.stdin,
      args: request.args,
      maxOutputBytes: OUTPUT_BYTES,
    },
    RUN_BUDGET_MS,
  );
  if (reply.timedOut) return { timedOut: true, request, elapsedMs: Date.now() - started };
  const compile = compileVerdict({ success: reply.compile.success, stderr: reply.compile.stderr });
  const execution = reply.execution
    ? executionBlock(reply.execution, Date.now() - started)
    : notRunBlock("compile_failed");
  return { request, compile, execution, elapsedMs: Date.now() - started };
}

/**
 * The pure request handler: every route returns `{ status, headers, body }`, so
 * the same code runs behind Vercel's Node adapter and behind a local `http`
 * server in the tests.
 */
export async function handle({ method, pathname, headers = {}, body = "" }) {
  const supplied = headers["x-request-id"];
  const id = requestId(supplied);
  if (id === null) {
    return sendProblem(
      new ApiError({
        status: 400,
        slug: "invalid-request-id",
        title: "Malformed X-Request-Id",
        detail: "X-Request-Id must be 8-64 characters of [A-Za-z0-9._-].",
      }),
      requestId(undefined),
    );
  }

  if (method === "OPTIONS") {
    return {
      status: 204,
      headers: {
        ...jsonHeaders({ "x-request-id": id }),
        "access-control-allow-methods": "GET, POST, OPTIONS",
        "access-control-allow-headers": "authorization, content-type, x-request-id",
        "content-length": "0",
      },
      body: "",
    };
  }

  let rateHeaders = {};
  try {
    if (method === "GET" && LANDING_PATHS.has(pathname)) return sendHtml(landingPage(), id);
    if (method === "GET" && pathname === "/api/version") return send(200, versionBody(), id);
    if (method === "GET" && pathname === "/api/health") return send(200, healthBody(), id);
    if (pathname.startsWith("/api/artifacts/")) {
      if (method !== "GET") {
        throw new ApiError({
          status: 405,
          slug: "method-not-allowed",
          title: "Method not allowed",
          detail: `${method} is not supported on ${pathname}.`,
        });
      }
      const artifactId = pathname.slice("/api/artifacts/".length);
      const found = getArtifact(caller(headers), artifactId);
      if (!found) throw problems.notFound();
      return sendArtifact(found, id);
    }

    const mutating = { "/api/check": true, "/api/compile": true, "/api/run": true };
    if (mutating[pathname] && method === "POST") {
      const identity = caller(headers);
      if (identity === null) throw problems.unauthenticated();
      const declared = Number(headers["content-length"]);
      const declaredBytes = Number.isFinite(declared) && declared > 0 ? declared : 0;
      const encoding = String(headers["transfer-encoding"] ?? "").toLowerCase();
      if (encoding.includes("chunked") && declaredBytes === 0) {
        throw new ApiError({
          status: 411,
          slug: "length-required",
          title: "Content-Length required",
          detail: "Chunked request bodies are refused; send Content-Length so the request body cap can be enforced.",
        });
      }
      const bodyBytes = Math.max(Buffer.byteLength(body, "utf8"), declaredBytes);
      if (bodyBytes > MAX_BODY_BYTES) {
        throw problems.tooLarge(`request body exceeds ${MAX_BODY_BYTES} bytes (received ${bodyBytes})`);
      }
      const decision = admit(identity, { scope: pathname === "/api/run" ? "run" : "compile" });
      if (!decision.allowed) {
        rateHeaders = {
          "x-ratelimit-limit": String(decision.limit),
          "x-ratelimit-remaining": "0",
          "x-ratelimit-reset": String(decision.retryAfterSeconds),
        };
        if (decision.reason === "quota") {
          throw new ApiError({
            status: 429,
            slug: "quota-exceeded",
            title: "Daily request quota exhausted",
            detail: `this caller has used its ${decision.limit} requests for the UTC day; the quota resets at 00:00 UTC`,
            retryable: true,
            retryAfterSeconds: decision.retryAfterSeconds,
          });
        }
        if (decision.reason === "compile") {
          throw problems.compileRateLimited(
            `compile rate limit of ${decision.limit} requests per ${decision.windowSeconds} s exceeded for this caller`,
            decision.retryAfterSeconds,
          );
        }
        if (decision.reason === "run") {
          throw problems.executionRateLimited(
            `execution rate limit of ${decision.limit} requests per ${decision.windowSeconds} s exceeded for this caller`,
            decision.retryAfterSeconds,
          );
        }
        throw problems.rateLimited(
          `rate limit of ${decision.limit} requests per ${decision.windowSeconds} s exceeded for this caller`,
          decision.retryAfterSeconds,
        );
      }
      rateHeaders = {
        "x-ratelimit-limit": String(decision.limit),
        "x-ratelimit-remaining": String(decision.remaining),
        "x-ratelimit-reset": String(decision.resetSeconds),
      };
      const contentType = String(headers["content-type"] ?? "").split(";")[0].trim().toLowerCase();
      if (contentType !== "application/json") throw problems.unsupportedMediaType();
      const parsed = parseBody(body);
      const slot = acquireJob();
      if (!slot.allowed) throw problems.concurrencyLimited(slot.limit, slot.retryAfterSeconds);
      try {
        if (pathname === "/api/run") {
          const outcome = await runOnce(parsed);
          const compile = outcome.timedOut ? exhaustedVerdict() : outcome.compile;
          const execution = outcome.timedOut ? timedOutBlock(RUN_BUDGET_MS) : outcome.execution;
          return send(200, {
            request_id: id,
            api_version: API_VERSION,
            compile,
            execution,
            toolchain: toolchainIdentity(),
            limits_applied: limitsApplied(OUTPUT_BYTES),
            timing: { total_ms: outcome.elapsedMs },
          }, id, rateHeaders);
        }

        const outcome = await compileOnly(parsed, COMPILE_BUDGET_MS);
        const verdict = outcome.timedOut ? exhaustedVerdict() : outcome.verdict;
        const payload = {
          request_id: id,
          api_version: API_VERSION,
          ...verdict,
          limits_applied: limitsApplied(OUTPUT_BYTES),
          timing: { total_ms: outcome.elapsedMs },
        };
        if (pathname === "/api/compile") {
          payload.artifact =
            verdict.status === "PASS" && outcome.wasm
              ? artifactBlock(outcome.wasm, identity, outcome.request?.inlineArtifact === true)
              : null;
        }
        return send(200, payload, id, rateHeaders);
      } finally {
        releaseJob();
      }
    }

    if (LANDING_PATHS.has(pathname) || ["/api/check", "/api/compile", "/api/run", "/api/version", "/api/health"].includes(pathname)) {
      throw new ApiError({
        status: 405,
        slug: "method-not-allowed",
        title: "Method not allowed",
        detail: `${method} is not supported on ${pathname}.`,
      });
    }
    throw new ApiError({
      status: 404,
      slug: "not-found",
      title: "No such endpoint",
      detail: `${pathname} is not part of the /api contract.`,
    });
  } catch (error) {
    if (error instanceof ApiError) return sendProblem(error, id, rateHeaders);
    return sendProblem(
      problems.internal(String(error?.message ?? error).slice(0, 300)),
      id,
      rateHeaders,
    );
  }
}
