/*
 * Sandbox that runs the C+ browser pipeline off the page thread.
 *
 * Lowering, Clang, wasm-ld and the WASI shim are all synchronous WebAssembly
 * work. Running them in a worker keeps the page responsive and lets the host
 * enforce wall-clock limits: the WASI shim cannot interrupt a running module, so
 * terminating the worker is the only way to stop a program that never yields.
 *
 * One worker is reused across runs (it keeps the lowering frontend, the Clang
 * and LLD instances and the sysroot warm). It is discarded after a timeout, a
 * cancellation or a crash, and the next run starts a fresh one.
 *
 * A host that already runs this module inside its own worker thread (the
 * serverless compiler API does) keeps the pipeline in that thread instead of
 * nesting a second worker: the host owns isolation and termination there, so
 * cancel() has nothing to cancel and the watchdogs do not apply.
 */
export const DEFAULT_LIMITS = Object.freeze({
  compileMs: 30000,
  runMs: 5000
});

function isNodeRuntime() {
  return typeof process !== 'undefined' && process.versions && process.versions.node &&
    typeof window === 'undefined';
}

async function hostAlreadyIsolates() {
  if (!isNodeRuntime()) return false;
  const workerThreads = await import('node:worker_threads');
  return workerThreads.isMainThread === false;
}

function limitFailure(stage, error, message, extra) {
  return Object.assign({
    success: false,
    exitCode: 1,
    stdout: '',
    stderr: message,
    stage: stage,
    error: error,
    cancelled: false,
    timedOut: false,
    moduleBytes: 0
  }, extra || {});
}

export class Sandbox {
  constructor(options) {
    const opts = options || {};
    const limits = opts.limits || {};
    this.limits = {
      compileMs: typeof limits.compileMs === 'number' && limits.compileMs > 0 ? limits.compileMs : DEFAULT_LIMITS.compileMs,
      runMs: typeof limits.runMs === 'number' && limits.runMs > 0 ? limits.runMs : DEFAULT_LIMITS.runMs
    };
    this.worker = null;
    this.busy = false;
    this.pending = null;
    this.disposed = false;
    this.mode = null;
  }

  async ensureWorker() {
    if (this.worker) return this.worker;
    let worker;
    if (isNodeRuntime()) {
      const { Worker } = await import('node:worker_threads');
      worker = new Worker(new URL('./sandbox/node-worker.mjs', import.meta.url));
      worker.unref();
    } else {
      if (typeof Worker === 'undefined') {
        throw new Error('This environment has neither node worker_threads nor a browser Worker');
      }
      worker = new Worker(new URL('./sandbox/browser-worker.js', import.meta.url), { type: 'module' });
    }
    this.worker = worker;
    return worker;
  }

  killWorker() {
    const worker = this.worker;
    this.worker = null;
    if (!worker) return;
    try {
      worker.terminate();
    } catch (error) {
      /* terminating an already-dead worker is not actionable */
    }
  }

  dispose() {
    this.disposed = true;
    this.killWorker();
  }

  cancel() {
    const pending = this.pending;
    if (!pending) return false;
    this.killWorker();
    pending.finish(limitFailure('cancel', 'cancelled',
      '[playground] Execution cancelled by the host.\n', { cancelled: true }));
    return true;
  }

  run(input) {
    if (this.disposed) {
      return Promise.resolve(limitFailure('disposed', 'disposed', '[playground] Compiler was disposed.\n'));
    }
    if (this.busy) {
      return Promise.resolve(limitFailure('busy', 'busy',
        '[playground] The compiler is already running a program; wait for it or cancel it.\n'));
    }
    this.busy = true;

    return this.resolveMode().then((mode) => {
      if (mode === 'in-thread') return this.runInThread(input);
      return this.runInWorker(input);
    }).catch((error) => {
      this.busy = false;
      this.pending = null;
      return limitFailure('worker', 'worker',
        '[playground] Could not start the compiler worker: ' +
        (error && error.message ? error.message : String(error)) + '\n');
    });
  }

  async resolveMode() {
    if (!this.mode) this.mode = (await hostAlreadyIsolates()) ? 'in-thread' : 'worker';
    return this.mode;
  }

  async runInThread(input) {
    try {
      const { runPipeline } = await import('./pipeline.js');
      return await runPipeline(input);
    } catch (error) {
      return limitFailure('load', 'internal',
        '[playground] Compiler failed: ' + (error && error.message ? error.message : String(error)) + '\n');
    } finally {
      this.busy = false;
      this.pending = null;
    }
  }

  runInWorker(input) {
    return this.ensureWorker().then((worker) => new Promise((resolve) => {
      const self = this;
      let settled = false;
      let watchdog = null;
      let phase = 'compile';

      function detach() {
        if (typeof worker.off === 'function') {
          worker.off('message', onMessage);
          worker.off('error', onError);
          worker.off('exit', onExit);
        } else {
          worker.onmessage = null;
          worker.onerror = null;
        }
      }

      function clearWatchdog() {
        if (watchdog) clearTimeout(watchdog);
        watchdog = null;
      }

      function finish(result) {
        if (settled) return;
        settled = true;
        clearWatchdog();
        detach();
        self.pending = null;
        self.busy = false;
        if (self.worker === worker && isNodeRuntime()) {
          try { worker.unref(); } catch (error) { /* worker already gone */ }
        }
        resolve(result);
      }

      function armWatchdog(nextPhase) {
        phase = nextPhase;
        clearWatchdog();
        const limitMs = phase === 'run' ? self.limits.runMs : self.limits.compileMs;
        watchdog = setTimeout(function () {
          self.killWorker();
          finish(limitFailure(phase, 'timeout',
            '[playground] ' + (phase === 'run' ? 'Execution' : 'Compilation') + ' exceeded the ' +
            limitMs + ' ms limit; the worker was terminated.\n',
            { timedOut: true }));
        }, limitMs);
      }

      function onMessage(message) {
        if (!message || typeof message !== 'object') return;
        if (message.type === 'stage') {
          if (message.stage === 'compiled') armWatchdog('run');
          return;
        }
        if (message.type === 'result') {
          finish(message.result);
          return;
        }
        if (message.type === 'fatal') {
          self.killWorker();
          finish(limitFailure('worker', 'worker',
            '[playground] Compiler worker failed: ' + message.message + '\n'));
        }
      }

      function onError(error) {
        self.killWorker();
        finish(limitFailure(phase, 'worker',
          '[playground] Compiler worker failed: ' +
          (error && error.message ? error.message : String(error)) + '\n'));
      }

      function onExit(code) {
        if (settled) return;
        self.worker = null;
        finish(limitFailure(phase, 'worker',
          '[playground] Compiler worker exited with code ' + code + '.\n'));
      }

      this.pending = { finish: finish };

      if (typeof worker.on === 'function') {
        worker.on('message', onMessage);
        worker.on('error', onError);
        worker.on('exit', onExit);
        try { worker.ref(); } catch (error) { /* unref'd workers may refuse ref */ }
      } else {
        worker.onmessage = function (event) { onMessage(event.data); };
        worker.onerror = onError;
      }

      armWatchdog('compile');
      worker.postMessage({ type: 'job', payload: input || {} });
    })).catch((error) => {
      this.busy = false;
      this.pending = null;
      return limitFailure('worker', 'worker',
        '[playground] Could not start the compiler worker: ' +
        (error && error.message ? error.message : String(error)) + '\n');
    });
  }
}
