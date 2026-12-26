/*
 * C+ playground code visualizer tests.
 *
 * Run from the repository root:
 *   node website/tests/visualizer.test.mjs
 *
 * These tests load playground/visualizer.js in a Node VM and exercise the
 * teaching-subset interpreter: traced values, control flow, arrays, strings,
 * functions, recursion, output, printf formatting, unsupported constructs,
 * runtime errors and the step/call-depth limits. They also check that the
 * playground page wires the Visualize mode without external assets.
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const testsDir = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(testsDir, '..');

let passed = 0;
const tests = [];

function test(name, fn) {
  tests.push({ name, fn });
}

function read(relativePath) {
  return fs.readFileSync(path.join(root, relativePath), 'utf8');
}

function loadVisualizer() {
  const sandbox = {
    window: {},
    console,
    Map,
    Promise,
    Error,
    String,
    Boolean,
    Object,
    Array,
    Number,
    Math,
    parseInt,
    parseFloat,
    isFinite,
    isNaN
  };
  sandbox.window.window = sandbox.window;
  vm.createContext(sandbox);
  vm.runInContext(read('playground/visualizer.js'), sandbox, { filename: 'playground/visualizer.js' });
  return sandbox.window.CPlusVisualizer;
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
  vm.runInContext(read('playground/examples.js'), sandbox, { filename: 'playground/examples.js' });
  return sandbox.window.CPLUS_EXAMPLES;
}

const viz = loadVisualizer();

function trace(source, options) {
  return viz.visualize(source, options);
}

function activeSteps(result) {
  return result.steps.filter((step) => step.stack.length > 0);
}

function lastFrame(result) {
  const active = activeSteps(result);
  assert.ok(active.length > 0, 'expected at least one step with an active frame');
  const step = active[active.length - 1];
  return step.stack[step.stack.length - 1];
}

function variableValue(frame, name) {
  const all = frame.args.concat(frame.locals);
  const found = all.find((variable) => variable.name === name);
  assert.ok(found, 'variable ' + name + ' must be in scope');
  return found.value;
}

// ---------- API and basic tracing ----------

test('visualizer exposes its API and honest supported/unsupported lists', () => {
  assert.equal(typeof viz.visualize, 'function');
  assert.ok(Array.isArray(viz.supported) && viz.supported.length > 0);
  assert.ok(Array.isArray(viz.unsupported) && viz.unsupported.length > 0);
  assert.ok(viz.unsupported.some((line) => /pointer/i.test(line)));
  assert.ok(viz.unsupported.some((line) => /struct/i.test(line)));
});

test('scalar variables, arithmetic, comparison and printf are traced accurately', () => {
  const result = trace(`#include <stdio.h>
int main(void) {
    int a = 7;
    int b = 3;
    int q = a / b;
    int r = a % b;
    double half = a / 2.0;
    char c = 'A' + 1;
    bool ok = a > b;
    printf("%d %d %.1f %c %d\\n", q, r, half, c, ok);
    return 0;
}`);
  assert.equal(result.ok, true, JSON.stringify(result.error));
  assert.equal(result.exitCode, 0);
  assert.equal(result.output, '2 1 3.5 B 1\n');
  const frame = lastFrame(result);
  assert.equal(frame.name, 'main');
  assert.equal(variableValue(frame, 'a'), '7');
  assert.equal(variableValue(frame, 'b'), '3');
  assert.equal(variableValue(frame, 'q'), '2');
  assert.equal(variableValue(frame, 'r'), '1');
  assert.equal(variableValue(frame, 'half'), '3.5');
  assert.equal(variableValue(frame, 'c'), "'B'");
  assert.equal(variableValue(frame, 'ok'), 'true');
  const declQ = result.steps.find((step) => step.line === 6);
  assert.ok(declQ, 'declaration line should be recorded');
  assert.equal(variableValue(declQ.stack[0], 'q'), '2');
  const end = result.steps[result.steps.length - 1];
  assert.equal(end.event, 'end');
  assert.equal(end.stack.length, 0);
});

test('if/else executes only the taken branch and reports the condition result', () => {
  const result = trace(`int main(void) {
    int x = 5;
    int label = 0;
    if (x > 3) {
        label = 1;
    } else {
        label = 2;
    }
    return label;
}`);
  assert.equal(result.ok, true, JSON.stringify(result.error));
  assert.equal(result.exitCode, 1);
  const lines = new Set(result.steps.map((step) => step.line));
  assert.ok(lines.has(4), 'if line recorded');
  assert.ok(lines.has(5), 'then branch recorded');
  assert.ok(!lines.has(7), 'else branch must not execute');
  const conditionStep = result.steps.find((step) => step.line === 4);
  assert.match(conditionStep.description, /true/);
  assert.equal(variableValue(lastFrame(result), 'label'), '1');
});

test('for, while and do-while loops trace each iteration', () => {
  const result = trace(`int main(void) {
    int i = 0;
    int sum = 0;
    while (i < 4) {
        sum += i;
        i++;
    }
    for (int j = 0; j < 3; j++) {
        sum += j;
    }
    do {
        sum++;
    } while (sum < 20);
    return sum;
}`);
  assert.equal(result.ok, true, JSON.stringify(result.error));
  assert.equal(result.exitCode, 20);
  assert.equal(variableValue(lastFrame(result), 'sum'), '20');
  const whileSteps = result.steps.filter((step) => step.line === 4);
  assert.ok(whileSteps.length >= 5, 'while condition should be re-evaluated each iteration');
  assert.ok(whileSteps.some((step) => /false/.test(step.description)));
  const doSteps = result.steps.filter((step) => step.line === 12);
  assert.ok(doSteps.length >= 10, 'do-while body should repeat');
  const forLines = result.steps.filter((step) => step.line === 8);
  assert.ok(forLines.length >= 4, 'for header should repeat per iteration');
});

test('loop break and continue behave like C', () => {
  const result = trace(`int main(void) {
    int sum = 0;
    for (int i = 0; i < 6; i++) {
        if (i % 2 == 0) continue;
        if (i > 4) break;
        sum += i;
    }
    return sum;
}`);
  assert.equal(result.ok, true, JSON.stringify(result.error));
  assert.equal(result.exitCode, 4);
});

// ---------- Arrays and strings ----------

test('arrays show every element and follow C zero-fill and indexing rules', () => {
  const result = trace(`int main(void) {
    int values[5] = {1, 2, 3};
    values[3] = values[0] + values[1];
    int grid[2][2] = {{1, 2}, {3, 4}};
    grid[1][0] = grid[0][1];
    return values[3] + grid[1][0];
}`);
  assert.equal(result.ok, true, JSON.stringify(result.error));
  assert.equal(result.exitCode, 5);
  const frame = lastFrame(result);
  const values = frame.locals.find((variable) => variable.name === 'values');
  assert.equal(values.type, 'int[5]');
  assert.equal(values.value, '{1, 2, 3, 3, 0}');
  const grid = frame.locals.find((variable) => variable.name === 'grid');
  assert.equal(grid.type, 'int[2][2]');
  assert.equal(grid.value, '{{1, 2}, {2, 4}}');
});

test('array parameters alias the caller array', () => {
  const result = trace(`#include <stdio.h>
void fill(int a[], int n, int value) {
    for (int i = 0; i < n; i++) {
        a[i] = value + i;
    }
}
int main(void) {
    int nums[4];
    fill(nums, 4, 10);
    printf("%d %d %d %d\\n", nums[0], nums[1], nums[2], nums[3]);
    return 0;
}`);
  assert.equal(result.ok, true, JSON.stringify(result.error));
  assert.equal(result.output, '10 11 12 13\n');
  const nums = lastFrame(result).locals.find((variable) => variable.name === 'nums');
  assert.equal(nums.value, '{10, 11, 12, 13}');
});

test('char arrays and char * strings print and index correctly', () => {
  const result = trace(`#include <stdio.h>
int main(void) {
    char name[] = "C+";
    char *greeting = "hi";
    char code = name[1];
    printf("%s %s %c %d\\n", name, greeting, code, strlen(name));
    return 0;
}`);
  assert.equal(result.ok, true, JSON.stringify(result.error));
  assert.equal(result.output, 'C+ hi + 2\n');
  const frame = lastFrame(result);
  assert.equal(variableValue(frame, 'name'), '"C+"');
  assert.equal(variableValue(frame, 'greeting'), '"hi"');
  assert.equal(variableValue(frame, 'code'), "'+'");
  assert.equal(frame.locals.find((variable) => variable.name === 'name').type, 'char[3]');
  assert.equal(frame.locals.find((variable) => variable.name === 'greeting').type, 'char *');
});

test('printf formats common teaching specifiers', () => {
  const result = trace(`#include <stdio.h>
int main(void) {
    printf("%04d|%.2f|%5s|%c|%%\\n", 7, 3.14159, "ok", 'Z');
    puts("done");
    putchar('!');
    printf("\\n");
    return 0;
}`);
  assert.equal(result.ok, true, JSON.stringify(result.error));
  assert.equal(result.output, '0007|3.14|   ok|Z|%\ndone\n!\n');
});

test('C+ println/print, object-like #define and casts work in the subset', () => {
  const result = trace(`#define LIMIT 4
int main(void) {
    int sum = 0;
    for (int i = 0; i < LIMIT; i++) {
        sum += i;
    }
    double ratio = (double)sum / 2;
    println("sum = {}, ratio = {}", sum, ratio);
    return (int)ratio;
}`);
  assert.equal(result.ok, true, JSON.stringify(result.error));
  assert.equal(result.output, 'sum = 6, ratio = 3\n');
  assert.equal(result.exitCode, 3);
});

// ---------- Functions, call stack and recursion ----------

test('function calls expose arguments, locals and return values in the call stack', () => {
  const result = trace(`int combine(int a, int b) {
    int doubled = a * 2;
    return doubled + b;
}
int main(void) {
    int x = 5;
    int result = combine(x, 3);
    return result;
}`);
  assert.equal(result.ok, true, JSON.stringify(result.error));
  assert.equal(result.exitCode, 13);

  const callIndex = result.steps.findIndex((step) => step.event === 'call' && /combine/.test(step.description));
  assert.ok(callIndex >= 0, 'a call step is recorded');
  const callStep = result.steps[callIndex];
  assert.equal(callStep.stack.length, 2);
  assert.equal(callStep.stack[0].name, 'main');
  assert.equal(callStep.stack[1].name, 'combine');
  assert.deepEqual(
    JSON.parse(JSON.stringify(callStep.stack[1].args.map((arg) => [arg.name, arg.value]))),
    [['a', '5'], ['b', '3']]
  );
  assert.equal(variableValue(callStep.stack[0], 'x'), '5');

  const inside = result.steps.find((step) =>
    step.stack.length === 2 &&
    step.stack[1].locals.some((variable) => variable.name === 'doubled')
  );
  assert.ok(inside, 'a step inside combine shows its local');
  assert.equal(variableValue(inside.stack[1], 'doubled'), '10');

  const returnStep = result.steps.find((step) => step.event === 'return');
  assert.ok(returnStep);
  assert.match(returnStep.description, /combine\(5, 3\) returned 13/);
  assert.equal(returnStep.stack.length, 1, 'the returned frame is popped from the stack');
});

test('recursion grows and shrinks the call stack and returns the right value', () => {
  const result = trace(`#include <stdio.h>
int factorial(int n) {
    if (n <= 1) {
        return 1;
    }
    return n * factorial(n - 1);
}
int main(void) {
    int n = 4;
    printf("%d\\n", factorial(n));
    return 0;
}`);
  assert.equal(result.ok, true, JSON.stringify(result.error));
  assert.equal(result.output, '24\n');
  const maxDepth = Math.max(...result.steps.map((step) => step.stack.length));
  assert.equal(maxDepth, 5, 'main plus four factorial frames');
  const callSteps = result.steps.filter((step) => step.event === 'call');
  const returnSteps = result.steps.filter((step) => step.event === 'return');
  assert.equal(callSteps.length, 4);
  assert.equal(returnSteps.length, 4);
  const deepest = result.steps.find((step) => step.stack.length === 5);
  const top = deepest.stack[deepest.stack.length - 1];
  assert.equal(top.name, 'factorial');
  assert.equal(top.args[0].name, 'n');
  assert.equal(top.args[0].value, '1');
  assert.match(returnSteps[returnSteps.length - 1].description, /returned 24/);
  const end = result.steps[result.steps.length - 1];
  assert.equal(end.event, 'end');
  assert.equal(end.stack.length, 0);
});

// ---------- Output accumulation ----------

test('output accumulates across steps and records each chunk', () => {
  const result = trace(`#include <stdio.h>
int main(void) {
    for (int i = 1; i <= 3; i++) {
        printf("%d\\n", i);
    }
    return 0;
}`);
  assert.equal(result.ok, true, JSON.stringify(result.error));
  assert.equal(result.output, '1\n2\n3\n');
  const outputs = result.steps.map((step) => step.output);
  assert.ok(outputs.includes('1\n'));
  assert.ok(outputs.includes('1\n2\n'));
  assert.ok(outputs.includes('1\n2\n3\n'));
  const chunkSteps = result.steps.filter((step) => step.outputChunk);
  assert.deepEqual(JSON.parse(JSON.stringify(chunkSteps.map((step) => step.outputChunk))), ['1\n', '2\n', '3\n']);
});

// ---------- Honest failure handling ----------

test('unsupported constructs fail with a clear message and no fake steps', () => {
  const cases = [
    ['struct', `struct Point { int x; };\nint main(void) { return 0; }`],
    ['class', `class Box { int v; };\nint main(void) { return 0; }`],
    ['try/catch', `int main(void) { try { } catch (Exception e) { } return 0; }`],
    ['switch', `int main(void) { int x = 1; switch (x) { case 1: break; } return 0; }`],
    ['goto/label', `int main(void) { goto end; end: return 0; }`],
    ['pointer', `int main(void) { int x = 1; int *p = &x; return *p; }`],
    ['C+ stdlib string', `#include "stdlib/ctl/string.hp"\nint main(void) { string<arena> s = "x"; return 0; }`],
    ['global variable', `int g = 1;\nint main(void) { return g; }`],
    ['function-like macro', `#define SQ(x) ((x) * (x))\nint main(void) { return SQ(2); }`],
    ['scanf', `#include <stdio.h>\nint main(void) { int x = 0; scanf("%d", &x); return x; }`],
    ['3D array', `int main(void) { int a[2][2][2]; return 0; }`],
    ['main args', `int main(int argc, char *argv[]) { return 0; }`]
  ];
  for (const [label, source] of cases) {
    const result = trace(source);
    assert.equal(result.ok, false, label + ' must not visualize');
    assert.ok(result.error, label + ' must include an error');
    assert.equal(result.error.type, 'unsupported', label + ': ' + JSON.stringify(result.error));
    assert.match(result.error.message, /not supported|expects|only .* supported/i, label + ': ' + result.error.message);
    assert.ok(result.error.line >= 1, label + ' must report a line');
    assert.equal(result.steps.length, 0, label + ' must not fabricate steps');
  }
});

test('syntax errors report the line and execute nothing', () => {
  const result = trace(`int main(void) {
    int x = ;
    return 0;
}`);
  assert.equal(result.ok, false);
  assert.equal(result.error.type, 'syntax');
  assert.equal(result.error.line, 2);
  assert.equal(result.steps.length, 0);
  assert.equal(result.output, '');
});

test('runtime errors are reported instead of showing wrong state', () => {
  const oob = trace(`int main(void) {
    int a[3] = {1, 2, 3};
    a[5] = 1;
    return 0;
}`);
  assert.equal(oob.ok, false);
  assert.equal(oob.error.type, 'runtime');
  assert.match(oob.error.message, /out of bounds/);
  assert.equal(oob.error.line, 3);
  assert.ok(oob.steps.length > 0, 'prior accurate steps are retained');

  const div = trace(`int main(void) {
    int a = 1;
    int b = 0;
    return a / b;
}`);
  assert.equal(div.ok, false);
  assert.equal(div.error.type, 'runtime');
  assert.match(div.error.message, /division by zero/);
  assert.equal(div.error.line, 4);

  const uninit = trace(`int main(void) {
    int x;
    return x;
}`);
  assert.equal(uninit.ok, false);
  assert.equal(uninit.error.type, 'runtime');
  assert.match(uninit.error.message, /uninitialized/);
  assert.equal(uninit.error.line, 3);
  assert.equal(uninit.output, '');

  const badFormat = trace(`#include <stdio.h>
int main(void) {
    printf("%d %d\\n", 1);
    return 0;
}`);
  assert.equal(badFormat.ok, false);
  assert.equal(badFormat.error.type, 'runtime');
  assert.match(badFormat.error.message, /missing an argument/);
});

test('step and call-depth limits stop runaway programs cleanly', () => {
  const loop = trace(`int main(void) {
    while (1) { }
    return 0;
}`, { maxSteps: 40 });
  assert.equal(loop.ok, false);
  assert.equal(loop.error.type, 'limit');
  assert.match(loop.error.message, /step limit/);
  assert.equal(loop.steps.length, 40);

  const recursion = trace(`int runaway(int n) {
    return runaway(n + 1);
}
int main(void) {
    return runaway(0);
}`, { maxDepth: 12 });
  assert.equal(recursion.ok, false);
  assert.equal(recursion.error.type, 'runtime');
  assert.match(recursion.error.message, /maximum call depth/);
  assert.ok(recursion.steps.length <= 14, 'depth-limited recursion cannot grow unbounded');
});

// ---------- Example integration ----------

test('visualizer examples trace and match their documented output', () => {
  const expected = {
    'viz-factorial': '4! = 24\n',
    'viz-array-sum': 'sum = 15\nmax = 5\n',
    'viz-fizzbuzz': '1\n2\nFizz\n4\nBuzz\nFizz\n7\n8\nFizz\nBuzz\n'
  };
  const examples = loadExamples().filter((example) => example.id.startsWith('viz-'));
  assert.ok(examples.length >= 3, 'expected visualizer examples');
  for (const example of examples) {
    assert.ok(expected[example.id], 'missing expected output for ' + example.id);
    const result = trace(example.code);
    assert.equal(result.ok, true, example.id + ': ' + JSON.stringify(result.error));
    assert.equal(result.output, expected[example.id], example.id + ' output mismatch');
    assert.ok(result.steps.length > 5, example.id + ' should produce several steps');
    for (const step of result.steps) {
      assert.ok(step.line >= 1 && step.line <= result.lines.length, example.id + ' step line out of range');
      assert.ok(Array.isArray(step.stack));
      assert.equal(typeof step.output, 'string');
      assert.equal(typeof step.description, 'string');
    }
  }
});

// ---------- Playground page wiring ----------

test('playground page wires Visualize mode beside Run with no external assets', () => {
  const html = read('playground/index.html');
  for (const id of [
    'run-button', 'visualize-button', 'visualizer-panel', 'visualizer-error',
    'viz-first-button', 'viz-prev-button', 'viz-play-button', 'viz-next-button',
    'viz-last-button', 'viz-speed', 'viz-position', 'viz-description',
    'viz-stack', 'viz-variables', 'viz-output'
  ]) {
    assert.match(html, new RegExp('id="' + id + '"'), 'playground page needs #' + id);
  }
  assert.match(html, /<script src="visualizer\.js\?v=[^"]+"><\/script>/);
  assert.match(html, /<script src="playground\.js\?v=[^"]+"><\/script>/);
  assert.doesNotMatch(html, /<script[^>]+src="https?:\/\//, 'playground must not load external scripts');
  assert.doesNotMatch(html, /<link[^>]+rel="stylesheet"[^>]+href="https?:\/\//, 'playground must not load CDN stylesheets');
  const script = read('playground/playground.js');
  assert.match(script, /window\.CPlusVisualizer/);
  assert.match(script, /function runVisualize\(/);
  assert.match(script, /function resetVisualizer\(/);
  const css = read('playground/playground.css');
  assert.match(css, /\.visualizer-panel/);
  assert.match(css, /\.cm-viz-line/);
  assert.match(css, /@media \(max-width: 640px\)/);
  const visualizerSource = read('playground/visualizer.js');
  assert.doesNotMatch(visualizerSource, /\bfetch\s*\(|XMLHttpRequest|https?:\/\//, 'visualizer must be self-contained');
});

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

console.log('\nwebsite visualizer tests: ' + passed + ' passed, 0 skipped, 0 failed');
