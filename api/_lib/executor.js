import { Worker } from "node:worker_threads";

/**
 * A program that never returns cannot be signalled once it is inside
 * `wasi.start`, so execution runs in a worker thread the caller can terminate.
 * The worker outlives a warm invocation, which is what makes the cached
 * lowering frontend worth keeping.
 */
let worker = null;
let sequence = 0;
const pending = new Map();

function failAll(error) {
  for (const entry of pending.values()) {
    clearTimeout(entry.timer);
    entry.reject(error);
  }
  pending.clear();
}

function ensureWorker() {
  if (worker) return worker;
  // The worker must start from its own file, never inherit host flags such as
  // `--input-type=module` that only apply to `--eval` input.
  const started = new Worker(new URL("./worker.js", import.meta.url), { execArgv: [] });
  started.on("message", (message) => {
    const entry = pending.get(message.id);
    if (!entry) return;
    pending.delete(message.id);
    clearTimeout(entry.timer);
    if (message.error) entry.reject(new Error(message.error));
    else entry.resolve(message);
  });
  const drop = (error) => {
    // A worker terminated for a timeout exits after its replacement has already
    // been started; its exit must not fail requests queued on the new one.
    if (worker !== started) return;
    worker = null;
    failAll(error);
  };
  started.on("error", drop);
  started.on("exit", (code) => {
    if (code !== 0) drop(new Error(`compiler worker exited with code ${code}`));
    else if (worker === started) worker = null;
  });
  worker = started;
  return worker;
}

/**
 * Hand a pending job to the current worker and remember which worker hosts it,
 * so its timer terminates the worker actually running it.
 */
function postEntry(entry) {
  const current = ensureWorker();
  entry.worker = current;
  current.postMessage({ ...entry.payload, id: entry.id });
}

/**
 * Re-post every waiting job on a fresh worker. A job queued behind a job that
 * ran out of budget must not be abandoned: its old worker was terminated, and
 * its own timer would otherwise report a timeout for work that never started.
 * Each job keeps the timer started when it was submitted.
 */
function restartPending() {
  for (const entry of [...pending.values()]) {
    try {
      postEntry(entry);
    } catch (error) {
      pending.delete(entry.id);
      clearTimeout(entry.timer);
      entry.reject(error);
    }
  }
}

/** Drop the worker and everything waiting on it; used by tests and on shutdown. */
export async function shutdown() {
  const current = worker;
  worker = null;
  failAll(new Error("compiler worker was shut down"));
  if (current) await current.terminate().catch(() => {});
}

/** Returns `{ timedOut: true }` when the budget expires, else the worker's reply. */
export function submit(payload, budgetMs) {
  return new Promise((resolve, reject) => {
    const id = `job_${++sequence}`;
    const timer = setTimeout(() => {
      const entry = pending.get(id);
      if (!entry) return;
      pending.delete(id);
      const current = entry.worker;
      if (current && worker === current) worker = null;
      if (current) current.terminate().catch(() => {});
      resolve({ timedOut: true });
      restartPending();
    }, budgetMs);
    const entry = { id, payload, resolve, reject, timer, worker: null };
    pending.set(id, entry);
    try {
      postEntry(entry);
    } catch (error) {
      pending.delete(id);
      clearTimeout(timer);
      reject(error);
    }
  });
}
