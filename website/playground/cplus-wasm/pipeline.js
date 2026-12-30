/*
 * The C+ browser compilation pipeline.
 *
 *   1. C+ lowering frontend (WebAssembly, LLVM-free passes from compiler/).
 *   2. Clang wasm (browsercc) compiles the lowered C to a wasm object.
 *   3. wasm-ld links that object with the C+ runtime and wasi-libc.
 *   4. browser_wasi_shim executes the linked .wasm and captures stdout/stderr.
 *
 * This module must only run inside the sandbox worker (sandbox.js): lowering,
 * Clang, wasm-ld and the WASI shim all execute synchronously, so running them on
 * the page thread would freeze the tab and leave no way to stop a program that
 * never yields. `hooks.onStage('compiled', ...)` tells the host when compilation
 * has finished, which is when the execution watchdog takes over.
 */
import createFrontend from './cplus-frontend.js?v=20261230j';
import { Clang, LLD, setUpSysroot } from './vendor/browsercc/index.js';
import {
  CC1_ARGS,
  LINK_ARGS,
  GUEST_MEMORY_BYTES,
  GUEST_MEMORY_MIN_BYTES,
  GUEST_MEMORY_MAX_BYTES
} from './compiler-flags.js';
import { formatDiagnostics, lowerSource } from './cplus-lowering.js';
import { runWasm } from './run-wasm.js';
import { SAFELIB_HEADERS } from './safelibs-headers.js';

const assetBase = new URL('.', import.meta.url);

async function readAsset(name) {
  const url = new URL(name, assetBase);
  if (url.protocol === 'file:') {
    const { readFile } = await import('node:fs/promises');
    return new Uint8Array(await readFile(url));
  }
  const response = await fetch(url);
  if (!response.ok) {
    throw new Error('Could not load ' + name + ' (' + response.status + ')');
  }
  return new Uint8Array(await response.arrayBuffer());
}

let frontendPromise = null;

function getFrontend() {
  if (!frontendPromise) {
    frontendPromise = createFrontend();
  }
  return frontendPromise;
}

export function resetFrontend() {
  frontendPromise = null;
}

let assetsPromise = null;

function getAssets() {
  if (!assetsPromise) {
    assetsPromise = Promise.all([
      readAsset('sysroot.tar'),
      readAsset('cplus-runtime.wasmobj'),
      readAsset('mman-shim.wasmobj'),
      readAsset('safelibs-shim.wasmobj'),
      readAsset('datastack-tls.wasmobj')
    ]).then(function (values) {
      return { sysroot: values[0], runtimeObj: values[1], shimObj: values[2], safelibsObj: values[3], datastackTlsObj: values[4] };
    });
  }
  return assetsPromise;
}

function splitArgs(text) {
  const out = [];
  const re = /"([^"]*)"|'([^']*)'|[^\s]+/g;
  let m;
  while ((m = re.exec(String(text || ''))) !== null) {
    out.push(m[1] !== undefined ? m[1] : (m[2] !== undefined ? m[2] : m[0]));
  }
  return out;
}

export function resolveGuestMemoryBytes(value) {
  if (value === undefined) return GUEST_MEMORY_BYTES;
  if (
    typeof value !== 'number' ||
    !Number.isInteger(value) ||
    value < GUEST_MEMORY_MIN_BYTES ||
    value > GUEST_MEMORY_MAX_BYTES
  ) {
    return null;
  }
  return value;
}

function parseCompilerArgs(text) {
  const args = splitArgs(text);
  const extraCC1 = [];
  const extraDefines = [];
  const ignored = [];
  for (let i = 0; i < args.length; i++) {
    const arg = args[i];
    if (arg === '-O0' || arg === '-O1' || arg === '-O2' || arg === '-O3' || arg === '-Os' || arg === '-Oz') {
      extraCC1.push(arg);
    } else if (arg === '-g') {
      extraCC1.push('-g');
    } else if (arg.startsWith('-D')) {
      const def = arg.length > 2 ? arg : args[++i];
      if (def) {
        extraCC1.push('-D', def);
        extraDefines.push(def);
      }
    } else if (arg.startsWith('-I')) {
      const inc = arg.length > 2 ? arg.slice(2) : args[++i];
      if (inc) {
        extraCC1.push('-I', inc);
      }
    } else if (arg === '-Werror' || arg === '-Wall' || arg === '-Wextra' || arg.startsWith('-Wno-') || arg.startsWith('-f') || arg.startsWith('-std=')) {
      extraCC1.push(arg);
    } else if (arg === '-o' || arg === 'main.cp' || arg === './main.cp') {
      if (arg === '-o') i++;
    } else if (arg.length > 0) {
      ignored.push(arg);
    }
  }
  return { extraCC1: extraCC1, extraDefines: extraDefines, ignored: ignored };
}

function makeCC1Args(extraCC1) {
  const base = CC1_ARGS.slice();
  const out = [];
  let replacedO = false;
  for (let i = 0; i < base.length; i++) {
    const arg = base[i];
    if (/^-O/.test(arg) && extraCC1.some(function (x) { return /^-O/.test(x); })) {
      if (!replacedO) {
        extraCC1.forEach(function (x) { if (/^-O/.test(x)) out.push(x); });
        replacedO = true;
      }
      continue;
    }
    out.push(arg);
    if (arg === '-D' && i + 1 < base.length) {
      out.push(base[++i]);
    }
  }
  extraCC1.forEach(function (x) {
    if (/^-O/.test(x)) return;
    out.push(x);
  });
  return out;
}

function failure(stage, message, extra) {
  return Object.assign({
    success: false,
    exitCode: 1,
    stdout: '',
    stderr: message,
    stage: stage,
    error: stage,
    cancelled: false,
    timedOut: false,
    moduleBytes: 0
  }, extra || {});
}

export async function runPipeline(input, hooks) {
  const opts = input || {};
  const notify = function (stage, info) {
    if (hooks && typeof hooks.onStage === 'function') hooks.onStage(stage, info || {});
  };
  const text = String(opts.source === undefined || opts.source === null ? '' : opts.source);
  const action = opts.action === 'compile' ? 'compile' : 'run';
  const memoryBytes = resolveGuestMemoryBytes(opts.maxMemoryBytes);
  if (memoryBytes === null) {
    return failure(
      'compile',
      '[playground] maxMemoryBytes must be an integer between ' +
        GUEST_MEMORY_MIN_BYTES + ' and ' + GUEST_MEMORY_MAX_BYTES + ' bytes.\n'
    );
  }
  const timings = {};

  let frontend;
  let assets;
  try {
    const startedLoad = Date.now();
    frontend = await getFrontend();
    assets = await getAssets();
    timings.loadMs = Date.now() - startedLoad;
  } catch (error) {
    return failure('load', '[playground] Could not load the compiler bundle: ' +
      (error && error.message ? error.message : String(error)) + '\n', { error: 'module-load' });
  }

  let started = Date.now();
  let lowered;
  try {
    lowered = lowerSource(frontend, text, typeof opts.filename === 'string' ? opts.filename : undefined, opts.strict ? 1 : 0);
  } catch (error) {
    frontendPromise = null;
    const detail = error && error.message ? error.message : String(error);
    const diagnostic = {
      level: 'error',
      file: typeof opts.filename === 'string' ? opts.filename : 'main.cp',
      line: 1,
      column: 1,
      message: 'compiler frontend failed: ' + detail,
      help: 'the WebAssembly frontend was reset after the failure; retry the request'
    };
    return Object.assign(
      failure('lower', formatDiagnostics([diagnostic]), { error: 'frontend-trap' }),
      { timings: timings }
    );
  }
  timings.lowerMs = Date.now() - started;
  if (!lowered.ok) {
    return Object.assign(failure('lower', formatDiagnostics(lowered.diagnostics), { error: 'diagnostics' }),
      { timings: timings });
  }

  const parsedArgs = parseCompilerArgs(opts.args || '');
  let compileErr = '';
  if (parsedArgs.ignored.length) {
    compileErr += '[playground] Ignored unsupported compiler args: ' + parsedArgs.ignored.join(' ') + '\n';
  }
  if (parsedArgs.extraDefines.length) {
    compileErr += '[playground] Note: -D macros affect the C compile stage; they are not applied to the C+ lowering stage.\n';
  }

  started = Date.now();
  try {
    const clang = await Clang({
      thisProgram: 'clang',
      printErr: function (data) { compileErr += data + '\n'; }
    });
    const extra = Object.assign({}, SAFELIB_HEADERS, lowered.extraFiles);
    setUpSysroot(clang, assets.sysroot, extra);
    const loweredC = lowered.lowered.includes('<stdbool.h>') ? lowered.lowered
      : '#include <stdbool.h>\n' + lowered.lowered;
    clang.FS.writeFile('main.c', loweredC);
    const compileCode = clang.callMain(makeCC1Args(parsedArgs.extraCC1));
    if (compileCode !== 0) {
      return Object.assign(failure('compile', compileErr || 'C compilation failed.\n', { error: 'compile' }),
        { exitCode: compileCode || 1, timings: timings });
    }
    const obj = clang.FS.readFile('/tmp/cplus-main.o', { encoding: 'binary' });

    let linkErr = '';
    const lld = await LLD({
      thisProgram: 'wasm-ld',
      printErr: function (data) { linkErr += data + '\n'; }
    });
    setUpSysroot(lld, assets.sysroot, extra);
    lld.FS.writeFile('/tmp/cplus-main.o', obj);
    lld.FS.writeFile('/tmp/cplus-runtime.wasmobj', assets.runtimeObj);
    lld.FS.writeFile('/tmp/cplus-mman.o', assets.shimObj);
    lld.FS.writeFile('/tmp/cplus-safelibs.o', assets.safelibsObj);
    lld.FS.writeFile('/tmp/cplus-datastack-tls.wasmobj', assets.datastackTlsObj);
    const linkArgs = LINK_ARGS.slice();
    linkArgs.push('--max-memory=' + memoryBytes);
    const outIdx = linkArgs.indexOf('-o');
    if (outIdx > 0) linkArgs.splice(outIdx, 0, '/tmp/cplus-safelibs.o');
    else linkArgs.push('/tmp/cplus-safelibs.o');
    const linkCode = lld.callMain(linkArgs);
    timings.compileMs = Date.now() - started;
    if (linkCode !== 0) {
      return Object.assign(failure('link', (compileErr + linkErr) || 'WASM link failed.\n', { error: 'link' }),
        { exitCode: linkCode || 1, timings: timings });
    }
    const wasm = lld.FS.readFile('/tmp/cplus-main.wasm', { encoding: 'binary' });

    if (action === 'compile') {
      return {
        success: true,
        exitCode: 0,
        stdout: '[playground] Compilation succeeded. Generated WebAssembly module (' + wasm.length + ' bytes).\n',
        stderr: compileErr,
        wasm: wasm,
        stage: 'compile',
        error: null,
        cancelled: false,
        timedOut: false,
        moduleBytes: wasm.length,
        timings: timings
      };
    }

    notify('compiled', { moduleBytes: wasm.length });
    started = Date.now();
    const executed = await runWasm(wasm, opts.stdin || '', {
      args: opts.programArgs || [],
      maxOutputBytes: opts.maxOutputBytes,
      maxMemoryBytes: memoryBytes
    });
    timings.runMs = Date.now() - started;
    return {
      success: executed.exitCode === 0 && !executed.memoryExceeded && !executed.outputExceeded,
      exitCode: executed.exitCode,
      stdout: executed.stdout,
      stderr: compileErr + executed.stderr,
      stdoutTruncated: executed.stdoutTruncated,
      stderrTruncated: executed.stderrTruncated,
      outputExceeded: executed.outputExceeded,
      memoryExceeded: executed.memoryExceeded,
      guestMemoryBytes: executed.guestMemoryBytes,
      stage: 'run',
      error: null,
      cancelled: false,
      timedOut: false,
      moduleBytes: wasm.length,
      timings: timings
    };
  } catch (error) {
    return Object.assign(failure('compile',
      (compileErr ? compileErr + '\n' : '') + (error && error.message ? error.message : String(error)),
      { error: 'internal' }), { timings: timings });
  }
}
