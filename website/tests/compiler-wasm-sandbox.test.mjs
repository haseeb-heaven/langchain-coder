/*
 * Browser compiler sandbox tests: worker isolation, watchdogs and cancel().
 *
 * Run from the repository root:
 *   node website/tests/compiler-wasm-sandbox.test.mjs
 *
 * These tests drive the same compiler entry point the playground uses. They
 * prove that compilation and execution happen off the main thread: the
 * execution watchdog is a main-thread timer, so it can only fire at its limit if
 * the page thread is free while the program runs.
 */
import assert from 'node:assert/strict';
import { Worker } from 'node:worker_threads';
import { createCPlusCompiler } from '../playground/cplus-wasm/compiler.js';
import { Sandbox } from '../playground/cplus-wasm/sandbox.js';

const COMPILER_URL = new URL('../playground/cplus-wasm/compiler.js', import.meta.url).href;

const tests = [];
let passed = 0;

function test(name, fn) {
  tests.push({ name, fn });
}

const HELLO = '#include <stdio.h>\nint main(void) { printf("ok\\n"); return 0; }\n';
const SPIN = '#include <stdio.h>\nint main(void) { for (;;) { } return 0; }\n';
const MEMORY_HOG = [
  '#include <stdio.h>',
  '#include <stdlib.h>',
  '#include <string.h>',
  'static volatile void *keep[2048];',
  'int main(void) {',
  '  unsigned long n = 0;',
  '  for (unsigned long i = 0; i < 2048; i++) {',
  '    char *p = (char *)malloc(65536);',
  '    if (!p) break;',
  '    memset(p, 1, 65536);',
  '    keep[n] = p;',
  '    n++;',
  '  }',
  '  printf("oom %lu\\n", n);',
  '  return 0;',
  '}',
  '',
].join('\n');

test('a program that never returns is terminated at the execution limit', async () => {
  const compiler = await createCPlusCompiler({ limits: { runMs: 1500 } });
  const started = Date.now();
  const result = await compiler.run(SPIN);
  const elapsed = Date.now() - started;
  compiler.dispose();

  assert.equal(result.success, false);
  assert.equal(result.error, 'timeout', 'expected a timeout, got: ' + JSON.stringify(result.error));
  assert.equal(result.timedOut, true);
  assert.equal(result.cancelled, false);
  assert.match(result.stderr, /exceeded the 1500 ms limit/);
  assert.ok(elapsed < 20000, 'the watchdog fired late: ' + elapsed + 'ms');
});

test('the page thread stays responsive while a program runs', async () => {
  const compiler = await createCPlusCompiler({ limits: { runMs: 1500 } });
  const ticks = [];
  const started = Date.now();
  const heartbeat = setInterval(function () { ticks.push(Date.now() - started); }, 20);
  const result = await compiler.run(SPIN);
  clearInterval(heartbeat);
  compiler.dispose();

  assert.equal(result.error, 'timeout');
  assert.ok(ticks.length >= 5, 'the main thread ticked only ' + ticks.length + ' times during the run');
  let longestGap = ticks.length ? ticks[0] : 0;
  for (let i = 1; i < ticks.length; i++) longestGap = Math.max(longestGap, ticks[i] - ticks[i - 1]);
  assert.ok(longestGap < 1500, 'the main thread was blocked for ' + longestGap + 'ms');
});

test('cancel() stops a running program', async () => {
  const compiler = await createCPlusCompiler({ limits: { runMs: 60000 } });
  const pending = compiler.run(SPIN);
  await new Promise(function (resolve) { setTimeout(resolve, 2500); });
  const cancelled = compiler.cancel();
  const result = await pending;
  compiler.dispose();

  assert.equal(cancelled, true, 'cancel() reported nothing to cancel');
  assert.equal(result.cancelled, true);
  assert.equal(result.error, 'cancelled');
  assert.equal(result.success, false);
  assert.match(result.stderr, /cancelled by the host/);
});

test('cancel() before a run starts is a no-op', async () => {
  const compiler = await createCPlusCompiler();
  assert.equal(compiler.cancel(), false);
  compiler.dispose();
});

test('a fresh worker runs normally after a timeout', async () => {
  const compiler = await createCPlusCompiler({ limits: { runMs: 1500 } });
  const killed = await compiler.run(SPIN);
  assert.equal(killed.error, 'timeout');
  const recovered = await compiler.run(HELLO);
  compiler.dispose();

  assert.equal(recovered.success, true, recovered.stderr);
  assert.equal(recovered.exitCode, 0);
  assert.equal(recovered.stdout, 'ok\n');
  assert.equal(recovered.stage, 'run');
});

test('a program that exhausts guest memory is reported and the worker keeps running', async () => {
  const compiler = await createCPlusCompiler({ limits: { runMs: 20000 } });
  const result = await compiler.run(MEMORY_HOG);
  const recovered = await compiler.run(HELLO);
  compiler.dispose();

  assert.equal(result.memoryExceeded, true, JSON.stringify(result));
  assert.equal(result.timedOut, false);
  assert.equal(result.success, false);
  assert.match(result.stderr, /guest memory limit reached/);
  assert.equal(recovered.success, true, recovered.stderr);
  assert.equal(recovered.stdout, 'ok\n');
});

test('run options still reach the worker unchanged', async () => {
  const compiler = await createCPlusCompiler();
  const noisy = await compiler.run(
    '#include <stdio.h>\nint main(void) { for (int i = 0; i < 1000; i++) printf("0123456789"); return 0; }\n',
    { maxOutputBytes: 64 }
  );
  assert.equal(noisy.outputExceeded, true, 'maxOutputBytes was not applied');
  assert.ok(noisy.stdout.length <= 64, 'captured ' + noisy.stdout.length + ' bytes of stdout');

  const argv = await compiler.run(
    '#include <stdio.h>\nint main(int argc, char **argv) { printf("argc=%d argv0=%s argv1=%s\\n", argc, argv[0], argc > 1 ? argv[1] : "-"); return 0; }\n',
    { programArgs: ['alpha', 'beta'] }
  );
  assert.equal(argv.success, true, argv.stderr);
  assert.equal(argv.stdout, 'argc=2 argv0=alpha argv1=beta\n');

  const named = await compiler.run('int main(void) { int values[2]; return values[5]; }', { filename: 'demo.cp' });
  assert.equal(named.success, false);
  assert.match(named.stderr, /demo\.cp:1:/);

  const exitCode = await compiler.run('#include <stdio.h>\nint main(void) { printf("x\\n"); return 7; }\n');
  compiler.dispose();
  assert.equal(exitCode.success, false);
  assert.equal(exitCode.exitCode, 7);
  assert.equal(exitCode.stdout, 'x\n');
});

test('a fatal compiler reply terminates the worker so later runs start fresh', async () => {
  const sandbox = new Sandbox();
  const handlers = {};
  let terminated = false;
  const fake = {
    on(name, handler) { handlers[name] = handler; },
    off() {},
    ref() {},
    unref() {},
    terminate() { terminated = true; },
    postMessage() {
      setImmediate(() => handlers.message({ type: 'fatal', message: 'table index is out of bounds' }));
    }
  };
  sandbox.ensureWorker = async function () {
    sandbox.worker = fake;
    return fake;
  };
  const result = await sandbox.run({ source: HELLO });
  assert.equal(result.success, false);
  assert.equal(result.stage, 'worker');
  assert.match(result.stderr, /table index is out of bounds/);
  assert.equal(terminated, true, 'the worker survived a fatal reply');
  assert.equal(sandbox.worker, null);
});

test('deeply nested source fails cleanly and the next compile still runs', async () => {
  const compiler = await createCPlusCompiler({ limits: { runMs: 15000 } });
  const deep = 'int main(void){int x=' + '('.repeat(3000) + '1' + ')'.repeat(3000) + ';return x;}\n';
  const rejected = await compiler.run(deep, { action: 'compile' });
  const recovered = await compiler.run(HELLO);
  compiler.dispose();

  assert.equal(rejected.success, false);
  assert.match(rejected.stderr, /bracket nesting level exceeded maximum of 256/);
  assert.equal(recovered.success, true, recovered.stderr);
  assert.equal(recovered.stdout, 'ok\n');
});

test('a source containing a NUL byte is rejected rather than silently truncated', async () => {
  const compiler = await createCPlusCompiler();
  const source = 'int main(void){return 7;}\n\0\nint main(void){return 0;}\n';
  const result = await compiler.run(source, { action: 'compile' });
  compiler.dispose();

  assert.equal(result.success, false);
  assert.match(result.stderr, /null character/i);
});

test('the main thread runs the pipeline in a worker', async () => {
  const compiler = await createCPlusCompiler();
  const result = await compiler.run(HELLO);
  const isolation = compiler.isolation();
  compiler.dispose();
  assert.equal(result.success, true, result.stderr);
  assert.equal(isolation, 'worker');
});

test('a host that is already a worker runs the pipeline in place', async () => {
  const source = [
    'import { parentPort } from "node:worker_threads";',
    'import { createCPlusCompiler } from ' + JSON.stringify(COMPILER_URL) + ';',
    'const compiler = await createCPlusCompiler();',
    'const result = await compiler.run(' + JSON.stringify(HELLO) + ');',
    'parentPort.postMessage({ isolation: compiler.isolation(), result: { success: result.success, stdout: result.stdout, stderr: result.stderr } });',
    'compiler.dispose();',
    ''
  ].join('\n');
  const message = await new Promise((resolve, reject) => {
    const worker = new Worker(new URL('data:text/javascript,' + encodeURIComponent(source)), { type: 'module' });
    worker.once('message', resolve);
    worker.once('error', reject);
  });
  assert.equal(message.isolation, 'in-thread', 'a nested worker was spawned inside the host worker');
  assert.equal(message.result.success, true, message.result.stderr);
  assert.equal(message.result.stdout, 'ok\n');
});

for (const entry of tests) {
  try {
    await entry.fn();
    passed++;
    console.log('PASS ' + entry.name);
  } catch (error) {
    console.error('FAIL ' + entry.name);
    throw error;
  }
}

console.log('\nbrowser compiler sandbox tests: ' + passed + ' passed, 0 skipped, 0 failed');
