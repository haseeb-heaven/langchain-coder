#!/usr/bin/env node
// Run a wasm32-wasi module under Node's WASI preview1 runtime.
//
//   node tests/wasm/wasi-run.mjs [--preopen=host:guest] <module.wasm> [program args...]
//
// Program stdout/stderr pass through; stdin is forwarded. A clean WASI exit
// returns the module's exit code. WebAssembly traps (WASI's equivalent of
// SIGABRT) exit 70 after the module's own diagnostic has been printed.
// --preopen maps one host directory into the module's sandbox at `guest`;
// without it the module has no filesystem capability at all.
import { WASI } from 'node:wasi';
import { readFileSync } from 'node:fs';
import process from 'node:process';

const rawArgs = process.argv.slice(2);
const preopens = {};
let argIndex = 0;
while (argIndex < rawArgs.length && rawArgs[argIndex].startsWith('--preopen=')) {
  const spec = rawArgs[argIndex].slice('--preopen='.length);
  const colon = spec.indexOf(':');
  if (colon <= 0 || colon === spec.length - 1) {
    console.error('usage: --preopen=<host-directory>:<guest-path>');
    process.exit(2);
  }
  preopens[spec.slice(colon + 1)] = spec.slice(0, colon);
  argIndex++;
}
const [modulePath, ...progArgs] = rawArgs.slice(argIndex);
if (!modulePath) {
  console.error('usage: wasi-run.mjs [--preopen=host:guest] <module.wasm> [args...]');
  process.exit(2);
}

const wasi = new WASI({
  version: 'preview1',
  args: [modulePath, ...progArgs],
  env: { CPLUS_FORCE_NO_THREAD_BACKEND: '1' },
  preopens,
  returnOnExit: true
});

try {
  const module = new WebAssembly.Module(readFileSync(modulePath));
  const instance = new WebAssembly.Instance(module, {
    wasi_snapshot_preview1: wasi.wasiImport
  });
  const code = wasi.start(instance);
  process.exit(typeof code === 'number' ? code : 0);
} catch (err) {
  console.error('wasm trap: ' + (err && err.message ? err.message : String(err)));
  process.exit(70);
}
