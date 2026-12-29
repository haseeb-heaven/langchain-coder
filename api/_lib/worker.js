import { parentPort } from "node:worker_threads";
import { createCPlusCompiler } from "../../website/playground/cplus-wasm/compiler.js";
import { resetFrontend } from "../../website/playground/cplus-wasm/pipeline.js";
import { runWasm } from "../../website/playground/cplus-wasm/run-wasm.js";

/**
 * One compile (and, for `run`, one execution) per message, in a worker thread
 * so the caller can terminate a program that never returns. The compiler is
 * cached per worker, so a warm instance reuses the loaded lowering frontend.
 */
let compilerPromise = null;

function compiler() {
  if (!compilerPromise) {
    compilerPromise = createCPlusCompiler().catch((error) => {
      compilerPromise = null;
      throw error;
    });
  }
  return compilerPromise;
}

/**
 * A WebAssembly trap leaves the lowering frontend instance unusable, so drop
 * both the cached compiler wrapper and its frontend. The next compile starts
 * from a fresh instance instead of failing with memory access errors.
 */
async function resetCompiler() {
  const pending = compilerPromise;
  compilerPromise = null;
  resetFrontend();
  if (!pending) return;
  try {
    const instance = await pending;
    if (instance && typeof instance.dispose === "function") instance.dispose();
  } catch {
    /* a compiler that failed to start has nothing to dispose */
  }
}

async function compile(payload) {
  const result = await (await compiler()).run(payload.source, {
    action: "compile",
    filename: payload.filename,
  });
  if (result && (result.error === "frontend-trap" || (result.stage === "load" && result.error === "internal"))) {
    await resetCompiler();
  }
  const wasm = result.wasm
    ? result.wasm.buffer.slice(result.wasm.byteOffset, result.wasm.byteOffset + result.wasm.byteLength)
    : null;
  return {
    compile: { success: result.success, exitCode: result.exitCode, stdout: result.stdout, stderr: result.stderr },
    wasm,
  };
}

async function handle(payload) {
  try {
    const { compile: verdict, wasm } = await compile(payload);
    if (payload.action === "run" && verdict.success && wasm) {
      const executed = await runWasm(new Uint8Array(wasm), payload.stdin, {
        args: payload.args,
        maxOutputBytes: payload.maxOutputBytes,
      });
      parentPort.postMessage({ id: payload.id, compile: verdict, execution: executed });
      return;
    }
    parentPort.postMessage({ id: payload.id, compile: verdict, execution: null, wasm }, wasm ? [wasm] : []);
  } catch (error) {
    await resetCompiler();
    parentPort.postMessage({ id: payload.id, error: String(error && error.message ? error.message : error) });
  }
}

// The cached compiler instance is not re-entrant: a second request that arrives
// while one is compiling would otherwise be rejected as "already running".
// Queue jobs so concurrent requests wait their turn instead of failing.
let queue = Promise.resolve();

parentPort.on("message", (payload) => {
  queue = queue.then(() => handle(payload), () => handle(payload));
});
