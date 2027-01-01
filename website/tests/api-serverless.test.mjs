/*
 * Serverless C+ API tests: the same handler Vercel runs, behind a local
 * http server. Nothing here mocks the compiler — every response comes from a
 * real lowering pass, a real Clang wasm compile and, for /api/run, a real
 * WebAssembly program executing under the WASI shim.
 *
 *   node --test website/tests/api-serverless.test.mjs
 */
process.env.CPLUS_API_RUN_BUDGET_MS = "2500";
process.env.CPLUS_API_COMPILE_BUDGET_MS = "6000";
delete process.env.CPLUS_API_KEYS;
delete process.env.CPLUS_API_GIT_SHA;
delete process.env.CPLUS_API_RATE_LIMIT_REQUESTS;
delete process.env.CPLUS_API_RATE_LIMIT_WINDOW_MS;
delete process.env.CPLUS_API_DAILY_QUOTA;
delete process.env.CPLUS_API_RATE_LIMIT_COMPILE_REQUESTS;
delete process.env.CPLUS_API_RATE_LIMIT_RUN_REQUESTS;
delete process.env.CPLUS_API_MAX_CONCURRENT_JOBS;
delete process.env.CPLUS_API_MAX_ARTIFACT_BYTES;
delete process.env.CPLUS_API_INLINE_ARTIFACT_BYTES;
delete process.env.CPLUS_API_ARTIFACT_TTL_SECONDS;
delete process.env.CPLUS_API_ARTIFACT_STORE_ENTRIES;
delete process.env.CPLUS_API_ARTIFACT_STORE_BYTES;

const { test, after, beforeEach } = await import("node:test");
const assert = (await import("node:assert/strict")).default;
const { execFile } = await import("node:child_process");
const fs = await import("node:fs");
const os = await import("node:os");
const path = await import("node:path");
const http = await import("node:http");
const { serve } = await import("../../api/_lib/node.js");
const { handle } = await import("../../api/_lib/handler.js");
const { compileVerdict } = await import("../../api/_lib/contract.js");
const { default: landingHandler } = await import("../../api/index.js");
const { shutdown } = await import("../../api/_lib/executor.js");
const { resetLimitState } = await import("../../api/_lib/limits.js");
const { resetArtifactState } = await import("../../api/_lib/artifacts.js");

beforeEach(() => {
  resetLimitState();
  resetArtifactState();
});

async function withLimitEnv(values, run) {
  const saved = {};
  for (const [name, value] of Object.entries(values)) {
    saved[name] = process.env[name];
    process.env[name] = String(value);
  }
  resetLimitState();
  resetArtifactState();
  try {
    await run();
  } finally {
    for (const [name, value] of Object.entries(saved)) {
      if (value === undefined) delete process.env[name];
      else process.env[name] = value;
    }
    resetLimitState();
    resetArtifactState();
  }
}

// Run a handler in a child Node process without blocking this process's event
// loop: the local HTTP server lives here too, and a synchronous child would
// stall its keep-alive connections until they reset.
function runModuleScript(script, timeout) {
  return new Promise((resolve, reject) => {
    execFile(process.execPath, ["--input-type=module", "-e", script], {
      encoding: "utf8",
      timeout,
      env: { ...process.env, CPLUS_API_RATE_LIMIT_REQUESTS: "100", CPLUS_API_DAILY_QUOTA: "100" },
    }, (error, stdout, stderr) => {
      if (error) reject(new Error(error.message + (stderr ? "\n" + stderr : "")));
      else resolve(stdout);
    });
  });
}

const routes = new Map(
  ["/api/version", "/api/health", "/api/check", "/api/compile", "/api/run"].map((path) => [path, serve(path)]),
);
routes.set("/", landingHandler);

const server = http.createServer(async (req, res) => {
  const { pathname } = new URL(req.url, "http://localhost");
  const handler = routes.get(pathname) ?? (pathname.startsWith("/api/artifacts/") ? serve(pathname) : null);
  if (!handler) {
    res.statusCode = 404;
    res.end("no such route");
    return;
  }
  const chunks = [];
  for await (const chunk of req) chunks.push(chunk);
  req.body = Buffer.concat(chunks).toString("utf8");
  await handler(req, res);
});

await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
const origin = `http://127.0.0.1:${server.address().port}`;
after(async () => {
  await shutdown();
  await new Promise((resolve) => server.close(resolve));
});

async function call(path, { method = "POST", body, headers = {} } = {}) {
  const init = { method, headers: { "content-type": "application/json", ...headers } };
  if (body !== undefined) init.body = typeof body === "string" ? body : JSON.stringify(body);
  const response = await fetch(`${origin}${path}`, init);
  const text = await response.text();
  const type = response.headers.get("content-type") ?? "";
  return {
    status: response.status,
    type,
    headers: response.headers,
    text,
    json: type.includes("json") && text ? JSON.parse(text) : null,
  };
}

async function callRaw(path, { method = "GET", headers = {} } = {}) {
  const response = await fetch(`${origin}${path}`, { method, headers });
  const bytes = Buffer.from(await response.arrayBuffer());
  const type = response.headers.get("content-type") ?? "";
  return {
    status: response.status,
    type,
    headers: response.headers,
    bytes,
    json: type.includes("json") && bytes.length ? JSON.parse(bytes.toString("utf8")) : null,
  };
}

const HELLO = '#include <stdio.h>\nint main(void){printf("hello\\n");return 0;}\n';
const SUM = '#include <stdio.h>\nint main(void){int a=0,b=0;scanf("%d %d",&a,&b);printf("sum=%d\\n",a+b);return 0;}\n';
const BOUNDS = "int main(void){int a[4]={0};return a[5];}\n";
const DEEP_NESTED = "int main(void){int x=" + "(".repeat(3000) + "1" + ")".repeat(3000) + ";return x;}\n";
const NUL_SOURCE = "int main(void){return 7;}\n\0\nint main(void){return 0;}\n";
const MEMORY_HOG = [
  "#include <stdio.h>",
  "#include <stdlib.h>",
  "#include <string.h>",
  "static volatile void *keep[2048];",
  "int main(void){",
  "  unsigned long n=0;",
  "  for(unsigned long i=0;i<2048;i++){",
  "    char *p=(char*)malloc(65536);",
  "    if(!p)break;",
  "    memset(p,1,65536);",
  "    keep[n]=p;",
  "    n++;",
  "  }",
  '  printf("allocated %lu\\n",n);',
  "  return 0;",
  "}",
  "",
].join("\n");

test("the root serves a landing page listing every endpoint with a curl example", async () => {
  const response = await call("/", { method: "GET" });
  assert.equal(response.status, 200);
  assert.match(response.type, /text\/html/);
  for (const path of ["/api/version", "/api/health", "/api/check", "/api/compile", "/api/run"]) {
    assert.match(response.text, new RegExp(`curl -s[^\\n]*${path.replace(/\//g, "\\/")}`));
  }
  assert.match(response.text, /github\.com\/haseeb-heaven\/c-plus/);
});

test("a GET on the landing page does not consume the caller's rate limit or quota", async () => {
  await withLimitEnv(
    { CPLUS_API_RATE_LIMIT_REQUESTS: 1, CPLUS_API_RATE_LIMIT_WINDOW_MS: 60000, CPLUS_API_DAILY_QUOTA: 1 },
    async () => {
      const headers = { "x-forwarded-for": "198.51.100.9" };
      assert.equal((await call("/", { method: "GET", headers })).status, 200);
      assert.equal((await call("/", { method: "GET", headers })).status, 200);
      const check = await call("/api/check", { body: { source: { content: HELLO } }, headers });
      assert.equal(check.status, 200);
      assert.equal(check.json.status, "PASS");
    },
  );
});

test("version reports a wasm target and an open deployment", async () => {
  const response = await call("/api/version", { method: "GET" });
  assert.equal(response.status, 200);
  assert.equal(response.json.api.prefix, "/api");
  assert.equal(response.json.compiler.compiler.version, "C+ wasm bundle");
  assert.equal(response.json.compiler.frontend.id, "wasm_frontend_llvm_free");
  assert.equal(response.json.compiler.frontend.parity, "reduced_lowering_only");
  assert.equal(response.json.compiler.backend.version, null, "a target triple is not a backend version");
  assert.deepEqual(response.json.capabilities.targets, ["wasm32_wasi"]);
  assert.equal(response.json.capabilities.execution.sandbox.network, "denied");
  assert.ok(response.json.capabilities.execution.enforced_limits.includes("memory_mb"));
  assert.ok(response.json.capabilities.execution.enforced_limits.includes("wall_time_ms"));
  assert.deepEqual(response.json.capabilities.execution.unenforced_limits, ["cpu_time_ms"]);
  assert.equal(response.json.capabilities.execution.memory_mb, 64);
  assert.equal(response.json.auth, "none");
});

test("compileVerdict preserves raw stderr and never fabricates FAIL without an error diagnostic", () => {
  const raw = "main.cp:1:5: error: [CPLUS-BOUNDS] index 5 is out of bounds\n  1 | int a[4];\n    | ^\nhelp: reduce the index\n";
  const fail = compileVerdict({ success: false, stderr: raw });
  assert.equal(fail.status, "FAIL");
  assert.equal(fail.reason, null);
  assert.equal(fail.diagnostics[0].code, "CPLUS-BOUNDS");
  assert.equal(fail.backend_log, raw, "backend_log must stay the raw stderr, not only the unparsed lines");
  assert.equal(fail.safety.warnings_as_errors, false);
  assert.equal(fail.toolchain.frontend.id, "wasm_frontend_llvm_free");

  const silent = compileVerdict({ success: false, stderr: "C+ compilation failed.\n" });
  assert.equal(silent.status, "UNKNOWN");
  assert.equal(silent.reason, "unclassified_failure");
  assert.equal(silent.backend_log, "C+ compilation failed.\n");
  assert.deepEqual(silent.diagnostics, []);

  const pass = compileVerdict({ success: true, stderr: "" });
  assert.equal(pass.status, "PASS");
  assert.equal(pass.reason, null);
});

test("version reports the rate limit, quota, body cap and retention policy in force", async () => {
  const response = await call("/api/version", { method: "GET" });
  assert.equal(response.status, 200);
  assert.equal(response.json.rate_limit.requests, 10);
  assert.equal(response.json.rate_limit.window_seconds, 60);
  assert.equal(response.json.rate_limit.scope, "per_api_key_or_client_ip");
  assert.equal(response.json.rate_limit.storage, "warm_function_instance_memory");
  assert.equal(response.json.rate_limit.scopes.compile.requests, 10);
  assert.equal(response.json.rate_limit.scopes.run.requests, 4);
  assert.equal(response.json.rate_limit.scopes.run.window_seconds, 60);
  assert.equal(response.json.quota.requests_per_day, 100);
  assert.equal(response.json.quota.reset, "utc_midnight");
  assert.equal(response.json.quota.storage, "warm_function_instance_memory");
  assert.equal(response.json.concurrency.max_concurrent_jobs, 4);
  assert.equal(response.json.concurrency.scope, "per_warm_function_instance");
  assert.equal(response.json.limits.max_body_bytes, 1024 * 1024 + 256 * 1024);
  assert.equal(response.json.limits.max_artifact_bytes, 8 * 1024 * 1024);
  assert.equal(response.json.limits.max_inline_artifact_bytes, 768 * 1024);
  assert.equal(response.json.limits.artifact_ttl_seconds, 300);
  assert.equal(response.json.limits.artifact_store_entries, 64);
  assert.equal(response.json.limits.artifact_store_bytes, 32 * 1024 * 1024);
  assert.equal(response.json.capabilities.artifacts.default_inline, false);
  assert.equal(response.json.capabilities.artifacts.inline_opt_in_field, "inline_artifact");
  assert.equal(response.json.capabilities.artifacts.retrieval_endpoint, "/api/artifacts/{artifact_id}");
  assert.equal(response.json.retention.source, "request_only");
  assert.equal(response.json.retention.artifacts, "in_memory_ttl_only");
  assert.equal(response.json.retention.request_logs, "no_source_or_output");
});

test("health names every bundled asset it needs", async () => {
  const response = await call("/api/health", { method: "GET" });
  assert.equal(response.status, 200);
  assert.equal(response.json.status, "ok");
  const names = response.json.checks.map((check) => check.name);
  assert.ok(names.includes("asset:vendor/browsercc/clang.wasm"));
  assert.ok(response.json.checks.every((check) => check.status === "ok"));
});

test("check reports a static bounds violation as a located CPLUS-BOUNDS diagnostic", async () => {
  const response = await call("/api/check", { body: { source: { content: BOUNDS, filename: "main.cp" }, options: { mode: "safe" } } });
  assert.equal(response.status, 200);
  assert.equal(response.json.status, "FAIL");
  const [diagnostic] = response.json.diagnostics;
  assert.equal(diagnostic.code, "CPLUS-BOUNDS");
  assert.equal(diagnostic.severity, "error");
  assert.equal(diagnostic.file, "main.cp");
  assert.equal(diagnostic.line, 1);
  assert.equal(diagnostic.origin, "cplus_frontend");
  assert.equal(response.json.safety.memory_safety_checked, false);
  assert.equal(response.json.safety.warnings_as_errors, false);
  assert.match(response.json.backend_log, /CPLUS-BOUNDS/);
});

test("check passes a program that compiles, and honours the caller's file name", async () => {
  const response = await call("/api/check", { body: { source: { content: HELLO, filename: "hello.cp" } } });
  assert.equal(response.status, 200);
  assert.equal(response.json.status, "PASS");
  assert.deepEqual(response.json.diagnostics, []);
  assert.equal(response.json.safety.memory_safety_checked, false);
  assert.equal(response.json.safety.warnings_as_errors, false);
  assert.equal(response.json.toolchain.frontend.parity, "reduced_lowering_only");
});

test("deeply nested source fails with a diagnostic and does not poison the cached compiler", async () => {
  const before = await call("/api/check", { body: { source: { content: HELLO } } });
  assert.equal(before.json.status, "PASS", JSON.stringify(before.json));
  const deep = await call("/api/check", { body: { source: { content: DEEP_NESTED } } });
  assert.equal(deep.status, 200);
  assert.equal(deep.json.status, "FAIL", JSON.stringify(deep.json));
  assert.ok(
    deep.json.diagnostics.some((d) => /bracket nesting level exceeded maximum of 256/.test(d.message)),
    JSON.stringify(deep.json.diagnostics),
  );
  assert.doesNotMatch(deep.json.backend_log, /table index is out of bounds/);
  const after = await call("/api/check", { body: { source: { content: HELLO } } });
  assert.equal(after.json.status, "PASS", JSON.stringify(after.json));
});

test("a source containing a NUL byte is rejected instead of truncated and executed", async () => {
  const response = await call("/api/run", { body: { source: { content: NUL_SOURCE } } });
  assert.equal(response.status, 200);
  assert.equal(response.json.compile.status, "FAIL", JSON.stringify(response.json));
  assert.ok(
    response.json.compile.diagnostics.some((d) => /null character/i.test(d.message)),
    JSON.stringify(response.json.compile.diagnostics),
  );
  assert.equal(response.json.execution.status, "NOT_RUN");
  assert.equal(response.json.execution.exit_code, null);
});

test("a compile that exhausts its budget is UNKNOWN with limits_only and keeps the timeout reason", async () => {
  const { execFileSync } = await import("node:child_process");
  const handlerUrl = new URL("../../api/_lib/handler.js", import.meta.url).href;
  const executorUrl = new URL("../../api/_lib/executor.js", import.meta.url).href;
  const script = `
    process.env.CPLUS_API_COMPILE_BUDGET_MS = "5";
    process.env.CPLUS_API_RUN_BUDGET_MS = "5";
    const { handle } = await import(${JSON.stringify(handlerUrl)});
    const { shutdown } = await import(${JSON.stringify(executorUrl)});
    const body = JSON.stringify({ source: { content: "int main(void){return 0;}\\n" } });
    const request = (pathname) => handle({
      method: "POST",
      pathname,
      headers: { "content-type": "application/json", "x-forwarded-for": "198.51.100.77", "content-length": String(Buffer.byteLength(body)) },
      body,
    });
    const check = await request("/api/check");
    const run = await request("/api/run");
    await shutdown();
    process.stdout.write(JSON.stringify({ check: JSON.parse(check.body), run: JSON.parse(run.body) }));
    process.exit(0);
  `;
  const stdout = execFileSync(process.execPath, ["--input-type=module", "-e", script], {
    encoding: "utf8",
    timeout: 20000,
    env: { ...process.env, CPLUS_API_RATE_LIMIT_REQUESTS: "100", CPLUS_API_DAILY_QUOTA: "100" },
  });
  const { check, run } = JSON.parse(stdout);
  assert.equal(check.status, "UNKNOWN");
  assert.equal(check.reason, "analysis_budget_exhausted");
  assert.deepEqual(check.diagnostics, []);
  assert.equal(check.safety.limits_only, true);
  assert.equal(check.safety.memory_safety_checked, false);
  assert.equal(run.compile.status, "UNKNOWN");
  assert.equal(run.compile.reason, "analysis_budget_exhausted");
  assert.equal(run.compile.safety.limits_only, true);
  assert.equal(run.execution.status, "TIMEOUT");
  assert.equal(run.execution.timed_out_at_ms, 5);
});

test("a request queued behind a timed-out job still compiles once the worker is replaced", async () => {
  const handlerUrl = new URL("../../api/_lib/handler.js", import.meta.url).href;
  const executorUrl = new URL("../../api/_lib/executor.js", import.meta.url).href;
  const script = `
    process.env.CPLUS_API_RUN_BUDGET_MS = "2000";
    process.env.CPLUS_API_COMPILE_BUDGET_MS = "20000";
    const { handle } = await import(${JSON.stringify(handlerUrl)});
    const { shutdown } = await import(${JSON.stringify(executorUrl)});
    const post = (pathname, content) => {
      const body = JSON.stringify({ source: { content } });
      return handle({
        method: "POST",
        pathname,
        headers: { "content-type": "application/json", "x-forwarded-for": "198.51.100.78", "content-length": String(Buffer.byteLength(body)) },
        body,
      });
    };
    const loop = post("/api/run", "int main(void){for(;;);return 0;}\\n");
    await new Promise((resolve) => setTimeout(resolve, 1500));
    const compile = post("/api/compile", ${JSON.stringify(HELLO)});
    const [first, second] = await Promise.all([loop, compile]);
    await shutdown();
    process.stdout.write(JSON.stringify({ loop: JSON.parse(first.body), compile: JSON.parse(second.body) }));
    process.exit(0);
  `;
  const stdout = await runModuleScript(script, 60000);
  const { loop, compile } = JSON.parse(stdout);
  assert.equal(loop.execution && loop.execution.status, "TIMEOUT", JSON.stringify(loop));
  assert.equal(compile.status, "PASS", JSON.stringify(compile));
  assert.deepEqual(compile.diagnostics, []);
  assert.equal(compile.artifact.kind, "wasm_module");
});

test("two jobs that time out in a row still let the next queued compile run", async () => {
  const handlerUrl = new URL("../../api/_lib/handler.js", import.meta.url).href;
  const executorUrl = new URL("../../api/_lib/executor.js", import.meta.url).href;
  const script = `
    process.env.CPLUS_API_RUN_BUDGET_MS = "2500";
    process.env.CPLUS_API_COMPILE_BUDGET_MS = "15000";
    const { handle } = await import(${JSON.stringify(handlerUrl)});
    const { shutdown } = await import(${JSON.stringify(executorUrl)});
    const post = (pathname, content) => {
      const body = JSON.stringify({ source: { content } });
      return handle({
        method: "POST",
        pathname,
        headers: { "content-type": "application/json", "x-forwarded-for": "198.51.100.79", "content-length": String(Buffer.byteLength(body)) },
        body,
      });
    };
    const loops = Promise.all([
      post("/api/run", "int main(void){for(;;);return 0;}\\n"),
      post("/api/run", "int main(void){for(;;);return 0;}\\n"),
    ]);
    await new Promise((resolve) => setTimeout(resolve, 100));
    const compile = post("/api/compile", ${JSON.stringify(HELLO)});
    const [timedOut, check] = await Promise.all([loops, compile]);
    await shutdown();
    process.stdout.write(JSON.stringify({
      loops: timedOut.map((reply) => JSON.parse(reply.body).execution.status),
      compile: JSON.parse(check.body),
    }));
    process.exit(0);
  `;
  const stdout = await runModuleScript(script, 60000);
  const { loops, compile } = JSON.parse(stdout);
  assert.deepEqual(loops, ["TIMEOUT", "TIMEOUT"]);
  assert.equal(compile.status, "PASS", JSON.stringify(compile));
  assert.deepEqual(compile.diagnostics, []);
  assert.equal(compile.artifact.kind, "wasm_module");
});

test("compile returns artifact metadata only by default and issues a retrieval handle", async () => {
  const response = await call("/api/compile", { body: { source: { content: HELLO } } });
  assert.equal(response.status, 200);
  assert.equal(response.json.status, "PASS");
  const artifact = response.json.artifact;
  assert.equal(artifact.kind, "wasm_module");
  assert.equal(artifact.media_type, "application/wasm");
  assert.ok(artifact.byte_length > 0);
  assert.match(artifact.sha256, /^[0-9a-f]{64}$/);
  assert.equal("inline_base64" in artifact, false, "inline bytes must not be returned by default");
  assert.equal("inline_truncated" in artifact, false);
  assert.match(artifact.artifact_id, /^[0-9a-f]{32}$/);
  assert.equal(artifact.url, `/api/artifacts/${artifact.artifact_id}`);
  assert.ok(Date.parse(artifact.expires_at) > Date.now());
});

test("inline_artifact opt-in returns exact wasm bytes and retrieval returns the identical module", async () => {
  const headers = { "x-forwarded-for": "198.51.100.70" };
  const response = await call("/api/compile", { body: { source: { content: HELLO }, inline_artifact: true }, headers });
  assert.equal(response.status, 200);
  assert.equal(response.json.status, "PASS");
  const artifact = response.json.artifact;
  assert.equal(artifact.inline_truncated, false);
  assert.equal(artifact.inline_omitted_reason, undefined);
  const bytes = Buffer.from(artifact.inline_base64, "base64");
  assert.equal(bytes.length, artifact.byte_length);
  const { createHash } = await import("node:crypto");
  assert.equal(createHash("sha256").update(bytes).digest("hex"), artifact.sha256);
  assert.equal(WebAssembly.validate(bytes), true, "opt-in bytes must be a valid wasm module");
  assert.ok(new WebAssembly.Module(bytes) instanceof WebAssembly.Module);

  const retrieved = await callRaw(artifact.url, { headers });
  assert.equal(retrieved.status, 200);
  assert.equal(retrieved.type, "application/wasm");
  assert.equal(retrieved.headers.get("x-artifact-sha256"), artifact.sha256);
  assert.equal(retrieved.bytes.length, artifact.byte_length);
  assert.ok(retrieved.bytes.equals(bytes), "stored artifact bytes must equal the inline bytes");
});

test("an artifact id is bound to its caller: a different identity gets 404, never the bytes", async () => {
  const owner = { "x-forwarded-for": "198.51.100.71" };
  const response = await call("/api/compile", { body: { source: { content: HELLO } }, headers: owner });
  const artifact = response.json.artifact;
  assert.equal((await callRaw(artifact.url, { headers: owner })).status, 200);

  const stranger = await callRaw(artifact.url, { headers: { "x-forwarded-for": "198.51.100.72" } });
  assert.equal(stranger.status, 404);
  assert.equal(stranger.json.type, "urn:cplus:problem:artifact-not-found");
  assert.match(stranger.json.detail, /not issued by this service|reclaimed/);

  const unknown = await callRaw("/api/artifacts/00000000000000000000000000000000", { headers: owner });
  assert.equal(unknown.status, 404);
  const malformed = await callRaw("/api/artifacts/not-an-id", { headers: owner });
  assert.equal(malformed.status, 404);
  assert.equal((await callRaw(artifact.url, { method: "POST", headers: owner })).status, 405);
});

test("a module over the inline limit omits the bytes, reports why, and never truncates", async () => {
  await withLimitEnv({ CPLUS_API_INLINE_ARTIFACT_BYTES: 512 }, async () => {
    const headers = { "x-forwarded-for": "198.51.100.73" };
    const response = await call("/api/compile", { body: { source: { content: HELLO }, inline_artifact: true }, headers });
    assert.equal(response.status, 200);
    const artifact = response.json.artifact;
    assert.ok(artifact.byte_length > 512);
    assert.equal(artifact.inline_base64, null);
    assert.equal(artifact.inline_omitted_reason, "artifact_exceeds_inline_limit");
    assert.equal(artifact.inline_limit_bytes, 512);
    assert.equal(artifact.inline_truncated, false);
    assert.match(artifact.artifact_id, /^[0-9a-f]{32}$/);
    const retrieved = await callRaw(artifact.url, { headers });
    assert.equal(retrieved.status, 200);
    assert.equal(retrieved.bytes.length, artifact.byte_length);
    const { createHash } = await import("node:crypto");
    assert.equal(createHash("sha256").update(retrieved.bytes).digest("hex"), artifact.sha256);
  });
});

test("a module over the max artifact size is not stored but metadata stays complete", async () => {
  await withLimitEnv({ CPLUS_API_MAX_ARTIFACT_BYTES: 512 }, async () => {
    const headers = { "x-forwarded-for": "198.51.100.74" };
    const response = await call("/api/compile", { body: { source: { content: HELLO }, inline_artifact: true }, headers });
    assert.equal(response.status, 200);
    const artifact = response.json.artifact;
    assert.ok(artifact.byte_length > 512);
    assert.equal(artifact.artifact_id, null);
    assert.equal(artifact.url, null);
    assert.equal(artifact.expires_at, null);
    assert.equal(artifact.retrieval_unavailable_reason, "artifact_exceeds_max_bytes");
    const bytes = Buffer.from(artifact.inline_base64, "base64");
    assert.equal(bytes.length, artifact.byte_length);
    const { createHash } = await import("node:crypto");
    assert.equal(createHash("sha256").update(bytes).digest("hex"), artifact.sha256);
  });
});

test("an expired artifact returns 404 after the TTL", async () => {
  await withLimitEnv({ CPLUS_API_ARTIFACT_TTL_SECONDS: 1 }, async () => {
    const headers = { "x-forwarded-for": "198.51.100.75" };
    const response = await call("/api/compile", { body: { source: { content: HELLO } }, headers });
    const artifact = response.json.artifact;
    assert.equal((await callRaw(artifact.url, { headers })).status, 200);
    await new Promise((resolve) => setTimeout(resolve, 1100));
    const expired = await callRaw(artifact.url, { headers });
    assert.equal(expired.status, 404);
    assert.equal(expired.json.type, "urn:cplus:problem:artifact-not-found");
  });
});

test("inline_artifact must be a boolean", async () => {
  const response = await call("/api/compile", { body: { source: { content: HELLO }, inline_artifact: "yes" } });
  assert.equal(response.status, 422);
  assert.ok(response.json.errors.some((error) => error.location === "/inline_artifact"));
});

test("run compiles, executes and returns the program's stdout", async () => {
  const response = await call("/api/run", { body: { source: { content: SUM }, stdin: "21 21\n" } });
  assert.equal(response.status, 200);
  assert.equal(response.json.compile.status, "PASS");
  assert.equal(response.json.execution.status, "EXITED");
  assert.equal(response.json.execution.exit_code, 0);
  assert.equal(response.json.execution.stdout, "sum=42\n");
  assert.equal(response.json.execution.stderr, "");
  assert.equal(response.json.execution.isolation, "wasi_preview1_no_host_access");
});

test("run never executes a program that failed to compile", async () => {
  const response = await call("/api/run", { body: { source: { content: BOUNDS } } });
  assert.equal(response.status, 200);
  assert.equal(response.json.compile.status, "FAIL");
  assert.equal(response.json.execution.status, "NOT_RUN");
  assert.equal(response.json.execution.reason, "compile_failed");
  assert.equal(response.json.execution.stdout, "");
});

test("run reports a non-zero exit code as EXITED, separate from the compile verdict", async () => {
  const response = await call("/api/run", { body: { source: { content: "int main(void){return 3;}\n" } } });
  assert.equal(response.json.compile.status, "PASS");
  assert.equal(response.json.execution.status, "EXITED");
  assert.equal(response.json.execution.exit_code, 3);
});

test("run stops capturing output past the byte budget and says so", async () => {
  const flood = '#include <stdio.h>\nint main(void){for(long i=0;i<200000;i++)printf("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\\n");return 0;}\n';
  const response = await call("/api/run", { body: { source: { content: flood } } });
  const execution = response.json.execution;
  assert.equal(execution.status, "RESOURCE_EXCEEDED");
  assert.equal(execution.limit_kind, "output_bytes");
  assert.equal(execution.stdout_truncated, true);
  assert.ok(execution.stdout.length <= 65536);
});

test("run terminates a program that never returns and reports TIMEOUT", async () => {
  const response = await call("/api/run", { body: { source: { content: "int main(void){for(;;);return 0;}\n" } } });
  assert.equal(response.status, 200);
  assert.equal(response.json.compile.status, "UNKNOWN");
  assert.equal(response.json.execution.status, "TIMEOUT");
  assert.equal(response.json.execution.timed_out_at_ms, 2500);
});

function runThroughHandler(sources) {
  const handlerUrl = new URL("../../api/_lib/handler.js", import.meta.url).href;
  const executorUrl = new URL("../../api/_lib/executor.js", import.meta.url).href;
  const script = `
    process.env.CPLUS_API_RUN_BUDGET_MS = "30000";
    const { handle } = await import(${JSON.stringify(handlerUrl)});
    const { shutdown } = await import(${JSON.stringify(executorUrl)});
    const sources = ${JSON.stringify(sources)};
    const request = (content) => {
      const body = JSON.stringify({ source: { content } });
      return handle({
        method: "POST",
        pathname: "/api/run",
        headers: {
          "content-type": "application/json",
          "x-forwarded-for": "198.51.100.60",
          "content-length": String(Buffer.byteLength(body)),
        },
        body,
      });
    };
    const replies = await Promise.all(sources.map((content) => request(content)));
    await shutdown();
    process.stdout.write(JSON.stringify(replies.map((reply) => JSON.parse(reply.body))));
    process.exit(0);
  `;
  const tempDir = fs.mkdtempSync(path.join(os.tmpdir(), "cplus-api-run-"));
  const scriptPath = path.join(tempDir, "run.mjs");
  fs.writeFileSync(scriptPath, script);
  return new Promise((resolve, reject) => {
    execFile(process.execPath, [scriptPath], {
      encoding: "utf8",
      timeout: 120000,
      env: { ...process.env, CPLUS_API_RATE_LIMIT_REQUESTS: "100", CPLUS_API_DAILY_QUOTA: "100" },
    }, (error, stdout) => {
      fs.rmSync(tempDir, { recursive: true, force: true });
      if (error) reject(error);
      else resolve(JSON.parse(stdout));
    });
  });
}

test("an allocation loop hits the guest memory ceiling and is reported as a resource error", async () => {
  const [hog] = await runThroughHandler([MEMORY_HOG]);
  assert.equal(hog.compile.status, "PASS");
  const execution = hog.execution;
  assert.equal(execution.status, "RESOURCE_EXCEEDED", JSON.stringify(execution));
  assert.equal(execution.limit_kind, "memory");
  assert.equal(execution.timed_out_at_ms, null);
  assert.equal(execution.exit_code, null);
  assert.match(execution.stderr, /guest memory limit reached/);
  assert.ok(execution.peak_memory_kb >= 64 * 1024 - 1024, `peak ${execution.peak_memory_kb}kB`);
  assert.equal(hog.limits_applied.memory_mb, 64);
  assert.equal(hog.execution.sandbox.guest_memory_bytes, 64 * 1024 * 1024);
});

test("another request completes normally while one request exhausts guest memory", async () => {
  const [hog, hello] = await runThroughHandler([MEMORY_HOG, HELLO]);
  assert.equal(hog.execution.status, "RESOURCE_EXCEEDED");
  assert.equal(hog.execution.limit_kind, "memory");
  assert.equal(hello.compile.status, "PASS");
  assert.equal(hello.execution.status, "EXITED", JSON.stringify(hello.execution));
  assert.equal(hello.execution.exit_code, 0);
  assert.equal(hello.execution.stdout, "hello\n");
});

test("compiler flags are rejected by name instead of silently ignored", async () => {
  const response = await call("/api/check", { body: { source: { content: HELLO }, options: { strict: true } } });
  assert.equal(response.status, 422);
  assert.equal(response.json.type, "urn:cplus:problem:unprocessable-request");
  assert.equal(response.json.errors[0].location, "/options/strict");
});

test("a legacy_c request is refused, not silently compiled as safe", async () => {
  const response = await call("/api/check", { body: { source: { content: HELLO }, options: { mode: "legacy_c" } } });
  assert.equal(response.status, 422);
  assert.equal(response.json.errors[0].location, "/options/mode");
});

test("an oversized body is refused before it reaches the compiler", async () => {
  const response = await call("/api/check", { body: { source: { content: "x".repeat(1024 * 1024 + 1) } } });
  assert.equal(response.status, 413);
  assert.equal(response.json.type, "urn:cplus:problem:payload-too-large");
});

test("a request body over the transport cap is refused with 413 before parsing", async () => {
  const padded = JSON.stringify({
    source: { content: "int main(void){return 0;}\n" },
    pad: "x".repeat(1024 * 1024 + 256 * 1024),
  });
  const response = await call("/api/check", { body: padded });
  assert.equal(response.status, 413);
  assert.equal(response.json.type, "urn:cplus:problem:payload-too-large");
  assert.match(response.json.detail, /request body exceeds/);
});

test("a declared content-length over the transport cap is refused even when the parsed body is smaller", async () => {
  const body = JSON.stringify({ source: { content: "int main(void){return 0;}\n" } });
  const response = await handle({
    method: "POST",
    pathname: "/api/check",
    headers: {
      "content-type": "application/json",
      "x-forwarded-for": "198.51.100.11",
      "content-length": String(2 * 1024 * 1024),
    },
    body,
  });
  assert.equal(response.status, 413);
  assert.equal(JSON.parse(response.body).type, "urn:cplus:problem:payload-too-large");
});

test("a chunked request body without Content-Length is refused with 411", async () => {
  const response = await handle({
    method: "POST",
    pathname: "/api/check",
    headers: {
      "content-type": "application/json",
      "x-forwarded-for": "198.51.100.13",
      "transfer-encoding": "chunked",
    },
    body: JSON.stringify({ source: { content: "int main(void){return 0;}\n" } }),
  });
  assert.equal(response.status, 411);
  assert.equal(JSON.parse(response.body).type, "urn:cplus:problem:length-required");
});

test("admitted error responses carry rate-limit headers", async () => {
  const response = await call("/api/check", {
    body: JSON.stringify({ source: { content: HELLO } }),
    headers: { "x-forwarded-for": "198.51.100.12", "content-type": "text/plain" },
  });
  assert.equal(response.status, 415);
  assert.equal(response.headers.get("x-ratelimit-limit"), "10");
  assert.ok(response.headers.get("x-ratelimit-remaining"));
  assert.ok(response.headers.get("x-ratelimit-reset"));
});

test("a caller is rate-limited after the per-minute allowance and told when to retry", async () => {
  await withLimitEnv(
    { CPLUS_API_RATE_LIMIT_REQUESTS: 2, CPLUS_API_RATE_LIMIT_WINDOW_MS: 60000, CPLUS_API_DAILY_QUOTA: 100 },
    async () => {
      const headers = { "x-forwarded-for": "198.51.100.7" };
      const body = { source: { content: BOUNDS } };
      assert.equal((await call("/api/check", { body, headers })).status, 200);
      const second = await call("/api/check", { body, headers });
      assert.equal(second.status, 200);
      assert.equal(second.headers.get("x-ratelimit-limit"), "2");
      assert.equal(second.headers.get("x-ratelimit-remaining"), "0");
      const third = await call("/api/check", { body, headers });
      assert.equal(third.status, 429);
      assert.equal(third.json.type, "urn:cplus:problem:rate-limited");
      assert.equal(third.json.retryable, true);
      assert.equal(third.headers.get("x-ratelimit-limit"), "2");
      assert.equal(third.headers.get("x-ratelimit-remaining"), "0");
      assert.ok(Number(third.headers.get("x-ratelimit-reset")) >= 1);
      const retryAfter = Number(third.headers.get("retry-after"));
      assert.ok(retryAfter >= 1 && retryAfter <= 60);
      const other = await call("/api/check", { body, headers: { "x-forwarded-for": "198.51.100.8" } });
      assert.equal(other.status, 200);
    },
  );
});

test("a caller that exhausts the daily quota gets 429 quota-exceeded with a reset time", async () => {
  await withLimitEnv(
    { CPLUS_API_RATE_LIMIT_REQUESTS: 100, CPLUS_API_RATE_LIMIT_WINDOW_MS: 60000, CPLUS_API_DAILY_QUOTA: 1 },
    async () => {
      const headers = { "x-forwarded-for": "198.51.100.20" };
      const body = { source: { content: BOUNDS } };
      assert.equal((await call("/api/check", { body, headers })).status, 200);
      const second = await call("/api/check", { body, headers });
      assert.equal(second.status, 429);
      assert.equal(second.json.type, "urn:cplus:problem:quota-exceeded");
      assert.equal(second.json.retryable, true);
      assert.equal(second.headers.get("x-ratelimit-limit"), "1");
      assert.equal(second.headers.get("x-ratelimit-remaining"), "0");
      assert.ok(Number(second.headers.get("x-ratelimit-reset")) >= 1);
      const retryAfter = Number(second.headers.get("retry-after"));
      assert.ok(retryAfter >= 1 && retryAfter <= 86400);
    },
  );
});

test("a caller is denied at the compile scope with its own problem type and the same headers", async () => {
  await withLimitEnv(
    {
      CPLUS_API_RATE_LIMIT_REQUESTS: 100,
      CPLUS_API_RATE_LIMIT_COMPILE_REQUESTS: 1,
      CPLUS_API_DAILY_QUOTA: 100,
    },
    async () => {
      const headers = { "x-forwarded-for": "198.51.100.41" };
      const body = { source: { content: BOUNDS } };
      const admitted = await call("/api/check", { body, headers });
      assert.equal(admitted.status, 200);
      assert.equal(admitted.headers.get("x-ratelimit-limit"), "100");
      const denied = await call("/api/check", { body, headers });
      assert.equal(denied.status, 429);
      assert.equal(denied.json.type, "urn:cplus:problem:compile-rate-limited");
      assert.equal(denied.json.retryable, true);
      assert.equal(denied.headers.get("x-ratelimit-limit"), "1");
      assert.equal(denied.headers.get("x-ratelimit-remaining"), "0");
      assert.ok(Number(denied.headers.get("x-ratelimit-reset")) >= 1);
      const retryAfter = Number(denied.headers.get("retry-after"));
      assert.ok(retryAfter >= 1 && retryAfter <= 60);
      const other = await call("/api/check", { body, headers: { "x-forwarded-for": "198.51.100.44" } });
      assert.equal(other.status, 200);
    },
  );
});

test("an execution caller is denied at the run scope while its compile scope still admits", async () => {
  await withLimitEnv(
    {
      CPLUS_API_RATE_LIMIT_REQUESTS: 100,
      CPLUS_API_RATE_LIMIT_COMPILE_REQUESTS: 100,
      CPLUS_API_RATE_LIMIT_RUN_REQUESTS: 1,
      CPLUS_API_DAILY_QUOTA: 100,
    },
    async () => {
      const headers = { "x-forwarded-for": "198.51.100.42" };
      const body = { source: { content: BOUNDS } };
      assert.equal((await call("/api/run", { body, headers })).status, 200);
      const denied = await call("/api/run", { body, headers });
      assert.equal(denied.status, 429);
      assert.equal(denied.json.type, "urn:cplus:problem:execution-rate-limited");
      assert.equal(denied.json.retryable, true);
      assert.equal(denied.headers.get("x-ratelimit-limit"), "1");
      assert.equal(denied.headers.get("x-ratelimit-remaining"), "0");
      assert.ok(Number(denied.headers.get("retry-after")) >= 1);
      const check = await call("/api/check", { body, headers });
      assert.equal(check.status, 200);
    },
  );
});

test("a second job on the same instance is refused while one is running and admitted once it ends", async () => {
  await withLimitEnv(
    {
      CPLUS_API_MAX_CONCURRENT_JOBS: 1,
      CPLUS_API_RATE_LIMIT_REQUESTS: 100,
      CPLUS_API_DAILY_QUOTA: 100,
    },
    async () => {
      const headers = { "x-forwarded-for": "198.51.100.43" };
      const slow = call("/api/run", {
        body: { source: { content: "int main(void){for(;;);return 0;}\n" } },
        headers,
      });
      await new Promise((resolve) => setTimeout(resolve, 50));
      const blocked = await call("/api/check", {
        body: { source: { content: BOUNDS } },
        headers,
      });
      assert.equal(blocked.status, 429);
      assert.equal(blocked.json.type, "urn:cplus:problem:concurrency-limited");
      assert.equal(blocked.json.retryable, true);
      assert.equal(blocked.headers.get("retry-after"), "1");
      assert.equal(blocked.headers.get("x-ratelimit-limit"), "100");
      assert.equal((await slow).status, 200);
      const after = await call("/api/check", { body: { source: { content: BOUNDS } }, headers });
      assert.equal(after.status, 200);
    },
  );
});

test("each configured key has its own rate-limit bucket", async () => {
  process.env.CPLUS_API_KEYS = "key-one-0123456789,key-two-0123456789";
  try {
    await withLimitEnv({ CPLUS_API_RATE_LIMIT_REQUESTS: 1, CPLUS_API_DAILY_QUOTA: 100 }, async () => {
      const body = { source: { content: BOUNDS } };
      const one = { authorization: "Bearer key-one-0123456789", "x-forwarded-for": "198.51.100.30" };
      const two = { authorization: "Bearer key-two-0123456789", "x-forwarded-for": "198.51.100.30" };
      assert.equal((await call("/api/check", { body, headers: one })).status, 200);
      assert.equal((await call("/api/check", { body, headers: one })).status, 429);
      assert.equal((await call("/api/check", { body, headers: two })).status, 200);
    });
  } finally {
    delete process.env.CPLUS_API_KEYS;
  }
});

test("a wrong media type is 415 and malformed JSON is 400", async () => {
  const wrongType = await call("/api/check", { body: "{}", headers: { "content-type": "text/plain" } });
  assert.equal(wrongType.status, 415);
  const jsonp = await call("/api/check", { body: "{}", headers: { "content-type": "application/jsonp" } });
  assert.equal(jsonp.status, 415);
  const badJson = await call("/api/check", { body: "{" });
  assert.equal(badJson.status, 400);
  assert.equal(badJson.json.type, "urn:cplus:problem:invalid-json");
});

test("unknown fields and unsafe filenames are refused by the closed request schema", async () => {
  const headers = { "x-forwarded-for": "198.51.100.61" };
  const unknownBody = await call("/api/check", {
    body: { source: { content: HELLO }, extra: true },
    headers,
  });
  assert.equal(unknownBody.status, 422);
  assert.ok(unknownBody.json.errors.some((error) => error.location === "/extra"));
  const unknownSource = await call("/api/check", {
    body: { source: { content: HELLO, flags: ["-O3"] } },
    headers,
  });
  assert.equal(unknownSource.status, 422);
  assert.ok(unknownSource.json.errors.some((error) => error.location === "/source/flags"));
  const unsafeName = await call("/api/check", {
    body: { source: { content: HELLO, filename: "..cp" } },
    headers,
  });
  assert.equal(unsafeName.status, 422);
  assert.ok(unsafeName.json.errors.some((error) => error.location === "/source/filename"));
});

test("an empty source string is a contract-valid request and reaches the compiler", async () => {
  const response = await call("/api/check", { body: { source: { content: "" } } });
  assert.equal(response.status, 200);
  assert.equal(response.json.status, "PASS");
});

test("an unknown path is a 404 problem and a known path rejects GET", async () => {
  const missing = await call("/api/nope", { method: "GET" });
  assert.equal(missing.status, 404);
  const wrongMethod = await call("/api/run", { method: "GET" });
  assert.equal(wrongMethod.status, 405);
});

test("a configured key is required, and a wrong one is refused", async () => {
  process.env.CPLUS_API_KEYS = "test-key-0123456789";
  try {
    const anonymous = await call("/api/check", { body: { source: { content: HELLO } } });
    assert.equal(anonymous.status, 401);
    assert.equal(anonymous.json.type, "urn:cplus:problem:unauthenticated");
    const wrong = await call("/api/check", { body: { source: { content: HELLO } }, headers: { authorization: "Bearer nope" } });
    assert.equal(wrong.status, 401);
    const right = await call("/api/check", {
      body: { source: { content: HELLO } },
      headers: { authorization: "Bearer test-key-0123456789" },
    });
    assert.equal(right.status, 200);
    assert.equal(right.json.status, "PASS");
  } finally {
    delete process.env.CPLUS_API_KEYS;
  }
});

test("OPTIONS preflight succeeds without touching the compiler", async () => {
  const response = await call("/api/check", { method: "OPTIONS", headers: { "x-request-id": "req-options-0001" } });
  assert.equal(response.status, 204);
  assert.equal(response.headers.get("x-request-id"), "req-options-0001");
  assert.equal(response.headers.get("access-control-allow-methods"), "GET, POST, OPTIONS");
  assert.match(response.headers.get("access-control-allow-headers"), /x-request-id/);
  assert.equal(response.text, "");
});

test("an invalid X-Request-Id is rejected and a valid one is echoed back", async () => {
  const bad = await call("/api/version", { method: "GET", headers: { "x-request-id": "bad id!" } });
  assert.equal(bad.status, 400);
  assert.equal(bad.json.type, "urn:cplus:problem:invalid-request-id");
  assert.match(bad.json.request_id, /^req_[0-9a-f]{26}$/);

  const good = await call("/api/version", { method: "GET", headers: { "x-request-id": "client-req_01.2" } });
  assert.equal(good.status, 200);
  assert.equal(good.headers.get("x-request-id"), "client-req_01.2");
  assert.equal(good.json.request_id, undefined);
});

test("the handler itself answers 404 for an unknown path", async () => {
  const result = await handle({ method: "GET", pathname: "/api/does-not-exist", headers: {} });
  assert.equal(result.status, 404);
  assert.equal(result.headers["content-type"], "application/problem+json; charset=utf-8");
  const body = JSON.parse(result.body);
  assert.equal(body.type, "urn:cplus:problem:not-found");
  assert.match(body.detail, /\/api\/does-not-exist/);
});

test("an unexpected exception becomes a 500 problem instead of a crash", async () => {
  const throwingHeaders = {
    "content-type": "application/json",
    get "x-forwarded-for"() {
      throw new Error("header lookup exploded");
    },
  };
  const result = await handle({
    method: "POST",
    pathname: "/api/check",
    headers: throwingHeaders,
    body: JSON.stringify({ source: { content: HELLO } }),
  });
  assert.equal(result.status, 500);
  const body = JSON.parse(result.body);
  assert.equal(body.type, "urn:cplus:problem:internal-error");
  assert.match(body.detail, /header lookup exploded/);
});

test("health reports unavailable assets when the bundle is missing", async () => {
  const fs = await import("node:fs");
  const os = await import("node:os");
  const path = await import("node:path");
  const { pathToFileURL, fileURLToPath } = await import("node:url");
  const repo = fileURLToPath(new URL("../..", import.meta.url));
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "cplus-api-health-"));
  try {
    fs.cpSync(path.join(repo, "api"), path.join(tmp, "api"), { recursive: true });
    fs.cpSync(path.join(repo, "services", "api", "src"), path.join(tmp, "services", "api", "src"), { recursive: true });
    const handlerUrl = pathToFileURL(path.join(tmp, "api", "_lib", "handler.js")).href;
    const { handle: degradedHandle } = await import(handlerUrl);
    const result = await degradedHandle({ method: "GET", pathname: "/api/health", headers: {} });
    assert.equal(result.status, 200);
    const body = JSON.parse(result.body);
    assert.equal(body.status, "unavailable");
    assert.ok(body.checks.some((check) => check.name === "asset:sysroot.tar" && check.status === "unavailable"));
    assert.ok(body.checks.some((check) => check.name === "asset:cplus-frontend.wasm" && check.status === "unavailable"));
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("runWasm reports unreadable wasm bytes as a stderr diagnostic", async () => {
  const { runWasm } = await import("../../website/playground/cplus-wasm/run-wasm.js");
  const result = await runWasm(new Uint8Array([0, 1, 2, 3]), "", {});
  assert.equal(result.exitCode, 1);
  assert.match(result.stderr, /^\[wasm\] /);
  assert.equal(result.stdoutTruncated, false);
  assert.equal(result.stderrTruncated, false);
  assert.equal(result.outputExceeded, false);
});

test("runWasm caps stdout and stderr together and flags both truncations", async () => {
  const { runPipeline } = await import("../../website/playground/cplus-wasm/pipeline.js");
  const { runWasm } = await import("../../website/playground/cplus-wasm/run-wasm.js");
  const source = '#include <stdio.h>\nint main(void){fputs("err\\n", stderr); printf("out\\n"); return 0;}\n';
  const compiled = await runPipeline({ source, action: "compile", filename: "main.cp" });
  assert.equal(compiled.success, true);
  const result = await runWasm(compiled.wasm, "", { maxOutputBytes: 1 });
  assert.equal(result.exitCode, 0);
  assert.equal(result.outputExceeded, true);
  assert.equal(result.stdoutTruncated, true);
  assert.equal(result.stderrTruncated, true);
  assert.ok(result.stdout.length <= 1);
  assert.ok(result.stderr.length <= 1);
});
