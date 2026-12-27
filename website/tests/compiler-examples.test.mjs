/*
 * Native C+ compiler tests for the playground examples.
 *
 * Run from the repository root:
 *   node website/tests/compiler-examples.test.mjs
 *
 * Uses the native compiler (./build/c+ or CPLUS_BIN). Without a compiler the
 * suite skips locally, but exits non-zero when CI is set: a run that skips
 * every case verifies nothing and must not report green. These tests verify
 * that the playground examples are real C+ code, that they print the output
 * they document, and that the compiler reports real diagnostics.
 */
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const testsDir = path.dirname(fileURLToPath(import.meta.url));
const websiteDir = path.resolve(testsDir, '..');
const repoRoot = path.resolve(websiteDir, '..');
const cplus = process.env.CPLUS_BIN || path.join(repoRoot, 'build', 'c+');

const tests = [];
let passed = 0;
let skipped = 0;

function test(name, fn) {
  tests.push({ name, fn });
}

function run(command, args, options = {}) {
  const result = spawnSync(command, args, {
    cwd: repoRoot,
    encoding: 'utf8',
    timeout: options.timeout || 30000,
    ...options
  });
  if (result.error) {
    throw result.error;
  }
  return {
    status: result.status,
    signal: result.signal,
    stdout: result.stdout || '',
    stderr: result.stderr || '',
    output: (result.stdout || '') + (result.stderr || '')
  };
}

function compilerWorks() {
  if (!fs.existsSync(cplus)) {
    return { ok: false, reason: 'compiler not found at ' + cplus };
  }
  try {
    fs.accessSync(cplus, fs.constants.X_OK);
  } catch {
    return { ok: false, reason: 'compiler is not executable at ' + cplus };
  }
  const check = run(cplus, ['--version']);
  if (check.status !== 0 || !/C\+/.test(check.output)) {
    return { ok: false, reason: 'compiler --version failed: ' + check.output.trim() };
  }
  return { ok: true };
}

const compilerState = compilerWorks();
let tempDir = null;

function getTempDir() {
  if (!tempDir) {
    tempDir = fs.mkdtempSync(path.join(os.tmpdir(), 'cplus-compiler-test-'));
  }
  return tempDir;
}

function writeProgram(name, code) {
  const file = path.join(getTempDir(), name);
  fs.writeFileSync(file, code, 'utf8');
  return file;
}

function compile(sourceName, code) {
  const source = writeProgram(sourceName, code);
  const binary = path.join(getTempDir(), sourceName.replace(/\.[^.]+$/, ''));
  const result = run(cplus, [source, '-o', binary]);
  return { result, binary };
}

// The SafeLibs examples link the Safe-C runtime archives, which the CMake c+
// target does not build. Build them on demand with the repository scripts so a
// clean checkout (and the website-tests native job) can run these examples.
function ensureSafeLibsArchives() {
  const archives = [
    ['build/safe/libcplus_safecrt.a', 'scripts/build_safecrt.sh'],
    ['build/libc/libcplus_hardened.a', 'tests/libc/build_libc.sh']
  ];
  for (const [archive, script] of archives) {
    if (fs.existsSync(path.join(repoRoot, archive))) {
      continue;
    }
    const result = run('sh', [script], { timeout: 300000 });
    if (result.status !== 0 || !fs.existsSync(path.join(repoRoot, archive))) {
      throw new Error('failed to build SafeLibs archive via ' + script + ':\n' + result.output);
    }
  }
}

function loadExamples() {
  const sandbox = {
    window: {},
    console,
    Promise,
    Error,
    String,
    Boolean,
    Object,
    Array
  };
  sandbox.window.window = sandbox.window;
  vm.createContext(sandbox);
  vm.runInContext(
    fs.readFileSync(path.join(websiteDir, 'playground', 'examples.js'), 'utf8'),
    sandbox,
    { filename: 'playground/examples.js' }
  );
  return sandbox.window.CPLUS_EXAMPLES;
}

// Exact stdout for every example the playground ships. Examples with an
// "Expected stdout (exact):" header must also agree with it (checked below),
// so the documented output a reader sees cannot drift from the real output.
const EXPECTED = {
  "tic-tac-toe-cli": "C+ CLI tic-tac-toe: you are X, computer is O.\n\n 1 | 2 | 3\n---+---+---\n 4 | 5 | 6\n---+---+---\n 7 | 8 | 9\n\nYour move (1-9, q to quit): \n O | 2 | 3\n---+---+---\n 4 | X | 6\n---+---+---\n 7 | 8 | 9\n\nYour move (1-9, q to quit): That cell is already taken.\n\n O | 2 | 3\n---+---+---\n 4 | X | 6\n---+---+---\n 7 | 8 | 9\n\nYour move (1-9, q to quit): \n O | O | 3\n---+---+---\n 4 | X | 6\n---+---+---\n 7 | 8 | X\n\nYour move (1-9, q to quit): bye\n",
  "stdlib-001-print-scan": "Enter an integer (scan): scan read: 42\nread_int read: 7\n",
  "stdlib-002-arrays": "Length is 5\nFirst is 10 and last is 0\nArray is [10, 20, 30, 0, 0]\n",
  "stdlib-003-vectors": "Popped 30, remaining=[10, 20]\n",
  "stdlib-004-strings": "Greeting: Hello, C+! (length 10)\n",
  "stdlib-005-deque-list": "Deque: [10, 20, 30] (front=10, back=30)\nList len=2 front=50 back=100\n",
  "stdlib-006-stack-queue": "Stack top=2 pop=2\nQueue front=10 pop=10\n",
  "stdlib-007-maps-sets": "User 1=95, has tag 10=true, fast[7]=777\n",
  "stdlib-008-try-catch": "Caught exception (code 101): STL container index out of bounds\nProgram continues, array is [10, 20, 30, 0, 0]\n",
  "stdlib-009-raii-scope": "Inner scoped len=2\nInner scope cleaned up deterministically\n",
  "stdlib-010-text-io-files": "C+ text I/O demo\nprintln formats values: int=7 double=3.5 text=ok\nEnter an integer (scan): scan=42\nread_int=7\nread_line='hello C+'\ntrim='alpha, beta, gamma' len=18\nreplace='alpha  beta  gamma'\nremove='alpha   gamma'\nsplit=3 first='red' second='green' third='blue'\nconvert int=1234 double=2.75\nfile bytes=18 contents='line one\nline two\n'\ndone\n",
  "stdlib-011-language-tour": "counter=15 twice=30\npoint=(3,4)\ncolor=green\nsum=12\ncaught code=101 message=STL container index out of bounds\ndone\nCounter drop value=15\n",
  "safelib-001-alloc-s": "Allocated 4 ints (16 bytes)\nGrown to 24 bytes, last=60\n",
  "safelib-002-memory-s": "dst[0]=1 dst[2]=1 dst[5]=4\n",
  "safelib-003-string-s": "buf='Hello, SafeLibs!' len=16\n",
  "safelib-004-format-s": "Formatted (19 bytes): item=widget count=7\n",
  "safelib-006-safe-c-dropin": "buf='Drop-in safe C' tracked_bytes=32\n",
  hello: 'TEXT Hello, world SIZE 12\nSAME true FIND 7\n',
  array: 'COUNT 3 MIDDLE 20\nFIRST 10 LAST 30\n',
  vector: 'COUNT 3 MIDDLE 20\nFRONT 10 BACK 30\n',
  stack: 'SIZE 3 TOP 30\nPOPPED 30 REMAIN 2\n',
  queue: 'SIZE 3 FRONT 10\nPOPPED 10 REMAIN 2\n',
  set: 'SIZE 2 HAS10 1 HAS9 0\nAFTER_REMOVE 1 HAS20 false\n',
  map: 'SIZE 2 KEY1 100 HAS2 1\nAFTER_REMOVE 1 GET1_RC -1\n',
  deque: 'SIZE 3 FRONT 10 BACK 30\nPOPPED 10 REMAIN 2\n',
  list: 'SIZE 3 MIDDLE 20\nPOPPED 30 REMAIN 2\n',
  'forward-list': 'SIZE 3 FRONT 10\nPOPPED 10 REMAIN 2\n',
  'priority-queue': 'SIZE 3 TOP 30\nPOPPED 30 REMAIN 2\n',
  'unordered-map': 'SIZE 2 ALPHA 1 HASBETA 1\nAFTER_REMOVE 1 HASALPHA 0\n',
  'unordered-set': 'SIZE 2 HAS7 1 HAS4 0\nAFTER_REMOVE 1 HAS3 false\n',
  'flat-map-set': 'MAP 2 KEY1 100\nSET 2 HAS10 1\n',
  'checked-access': 'Caught: STL container index out of bounds\n',
  'raii-drop': 'counter=15\nCounter drop value=15\n',
  'generic-swap': 'i=2,1 d=2.5,1.5\n',
  'memory-datastack': 'datastack value=42 deallocate_rc=0\n',
  'memory-pool': 'pool deallocate_rc=0\n',
  'memory-arena': 'arena value=99 used_before=4 used_after=0\n',
  'memory-apis-all-in-one': '=== datastack<int> ===\nallocated first=10 second=20\nout-of-order deallocate(first) rc=-1 (expected -1)\nLIFO deallocate(second) rc=0 deallocate(first) rc=0 (expected 0 0)\n=== pool<int> ===\nallocated first=100 live=1\nforeign deallocate(stack local) rc=-1 (expected -1)\npool deallocate(first) rc=0 live=0 (expected 0 0)\n=== arena ===\nallocated first=200 used=4\nafter reset used=0 (expected 0)\nallocate(0) rejected=1 (expected 1)\nALL MEMORY APIS OK\n',
  'viz-factorial': '4! = 24\n',
  'viz-array-sum': 'sum = 15\nmax = 5\n',
  'viz-fizzbuzz': '1\n2\nFizz\n4\nBuzz\nFizz\n7\n8\nFizz\nBuzz\n'
};

const DOC_MARKER = 'Expected stdout (exact):';

// The header comment an example shows to the reader, as plain stdout text.
function documentedOutput(code) {
  const start = code.indexOf(DOC_MARKER);
  if (start < 0) {
    return null;
  }
  const lines = [];
  for (const line of code.slice(start + DOC_MARKER.length).split('\n').slice(1)) {
    if (!line.startsWith(' * ')) {
      break;
    }
    lines.push(line.replace(/^ \* +/, ''));
  }
  return lines.length ? lines.join('\n') + '\n' : null;
}

test('native compiler reports its version', () => {
  const result = run(cplus, ['--version']);
  assert.equal(result.status, 0);
  assert.match(result.stdout, /^C\+ \d+\.\d+\.\d+/);
});

test('playground examples compile and run with the native compiler', () => {
  const examples = loadExamples();
  assert.ok(examples.length >= 4);

  for (const example of examples) {
    const expected = EXPECTED[example.id];
    assert.ok(expected, 'missing expected output for example: ' + example.id);

    const documented = documentedOutput(example.code);
    if (documented !== null) {
      assert.equal(documented, expected, example.id + ' does not match the output it documents');
    }

    const { result, binary } = compile(example.id + '.cp', example.code);
    assert.equal(result.status, 0, example.id + ' failed to compile:\n' + result.output);

    const runResult = run(binary, [], { input: example.stdin || '', cwd: getTempDir() });
    assert.equal(runResult.status, 0, example.id + ' failed at runtime:\n' + runResult.output);
    assert.equal(runResult.stdout, expected, example.id + ' printed unexpected output');
  }
});

test('standard C-compatible program compiles and runs', () => {
  const source = [
    '#include <stdio.h>',
    '',
    'int main(void) {',
    '    printf("standard C ok\\n");',
    '    return 0;',
    '}'
  ].join('\n');

  const { result, binary } = compile('standard.c', source);
  assert.equal(result.status, 0, result.output);

  const runResult = run(binary, []);
  assert.equal(runResult.status, 0, runResult.output);
  assert.equal(runResult.stdout, 'standard C ok\n');
});

test('C+ class with RAII drop() runs cleanup at scope exit', () => {
  const example = loadExamples().find((item) => item.id === 'raii-drop');
  assert.ok(example);

  const { result, binary } = compile('raii-drop.cp', example.code);
  assert.equal(result.status, 0, result.output);

  const runResult = run(binary, []);
  assert.equal(runResult.status, 0, runResult.output);
  assert.match(runResult.stdout, /counter=15/);
  assert.match(runResult.stdout, /Counter drop value=15/);
});

test('compile-time bounds violation is rejected', () => {
  const source = [
    'int main(void) {',
    '    int values[4] = {0};',
    '    values[20] = 1;',
    '    return 0;',
    '}'
  ].join('\n');

  const { result } = compile('bounds-fail.cp', source);
  assert.notEqual(result.status, 0, 'bounds violation must fail compilation');
  assert.match(result.output, /\[CPLUS-BOUNDS\]/);
});

test('invalid syntax and type errors are rejected', () => {
  const syntax = 'int main(void) {\n    int x = ;\n    return 0;\n}\n';
  const syntaxResult = compile('syntax-fail.cp', syntax);
  assert.notEqual(syntaxResult.result.status, 0, 'syntax error must fail compilation');
  assert.match(syntaxResult.result.output, /error:/);

  const typeError = [
    'struct Item { int value; };',
    '',
    'int main(void) {',
    '    struct Item *item = 0;',
    '    int wrong = item;',
    '    return wrong;',
    '}'
  ].join('\n');
  const typeResult = compile('type-fail.cp', typeError);
  assert.notEqual(typeResult.result.status, 0, 'type error must fail compilation');
  assert.match(typeResult.result.output, /error:/);
});

test('multiple sequential program runs give the same output', () => {
  const example = loadExamples().find((item) => item.id === 'hello');
  const { result, binary } = compile('sequential-hello.cp', example.code);
  assert.equal(result.status, 0, result.output);

  const first = run(binary, []);
  const second = run(binary, []);
  assert.equal(first.status, 0, first.output);
  assert.equal(second.status, 0, second.output);
  assert.equal(first.stdout, EXPECTED.hello);
  assert.equal(second.stdout, EXPECTED.hello);
});

test('each program run returns its own exit status', () => {
  const source = [
    '#include <stdio.h>',
    '',
    'int main(void) {',
    '    printf("exit check\\n");',
    '    return 7;',
    '}'
  ].join('\n');
  const { result, binary } = compile('exit-status.c', source);
  assert.equal(result.status, 0, result.output);

  const runResult = run(binary, []);
  assert.equal(runResult.status, 7);
  assert.equal(runResult.stdout, 'exit check\n');
});

function cleanup() {
  if (tempDir) {
    fs.rmSync(tempDir, { recursive: true, force: true });
  }
}

if (!compilerState.ok) {
  console.log('SKIP native compiler tests: ' + compilerState.reason);
  skipped = tests.length;
  cleanup();
  console.log('\ncompiler example tests: 0 passed, ' + skipped + ' skipped, 0 failed');
  if (process.env.CI) {
    // A run that skips every case verifies nothing; in CI that is a failure,
    // not a pass. The website-tests workflow builds build/c+ for this suite.
    console.error('FAIL native compiler missing in CI: all ' + skipped + ' cases skipped');
    process.exit(1);
  }
  process.exit(0);
}

try {
  ensureSafeLibsArchives();
  for (const { name, fn } of tests) {
    try {
      await fn();
      passed++;
      console.log('PASS ' + name);
    } catch (error) {
      console.error('FAIL ' + name);
      throw error;
    }
  }
} finally {
  cleanup();
}

console.log('\ncompiler example tests: ' + passed + ' passed, ' + skipped + ' skipped, 0 failed');
