/*
 * C+ website playground tests.
 *
 * Run from the repository root:
 *   node website/tests/playground.test.mjs
 *
 * These tests cover the static pages, the preloaded examples, the preview
 * fallback, and the WASM compiler adapter contract. The browser compiler
 * runtime tests live in compiler-wasm.test.mjs.
 */
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';
import {
  MARKERS,
  buildIndex,
  loadManifest,
  showcaseProjects
} from '../scripts/render-showcase.mjs';

const testsDir = path.dirname(fileURLToPath(import.meta.url));
const root = path.resolve(testsDir, '..');
const playgroundDir = path.join(root, 'playground');

let passed = 0;
let skipped = 0;
const tests = [];

function test(name, fn) {
  tests.push({ name, fn });
}

// The release the compiler reports. The landing page and the binary must agree:
// a release where `c+ --version` disagrees with the download link is a bug.
function compilerVersion() {
  const header = fs.readFileSync(path.join(root, '..', 'compiler', 'LangFeatures.h'), 'utf8');
  const match = header.match(/kLanguageVersion\s*=\s*"([^"]+)"/);
  assert.ok(match, 'compiler/LangFeatures.h must declare kLanguageVersion');
  return match[1];
}

function read(relativePath) {
  return fs.readFileSync(path.join(root, relativePath), 'utf8');
}

function loadInWindow(relativePath, extraContext = {}) {
  const sandbox = {
    window: {},
    console,
    Promise,
    Error,
    String,
    Boolean,
    Object,
    Array,
    ...extraContext
  };
  sandbox.window.window = sandbox.window;
  vm.createContext(sandbox);
  vm.runInContext(read(relativePath), sandbox, { filename: relativePath });
  return sandbox;
}

function loadExamples() {
  return loadInWindow('playground/examples.js').window.CPLUS_EXAMPLES;
}

// ---------- Static site checks ----------

test('landing page uses GitHub Pages canonical URL', () => {
  const html = read('index.html');
  assert.match(html, /rel="canonical" href="https:\/\/haseeb-heaven\.github\.io\/c-plus\/"/);
  assert.match(html, /href="playground\/"/);
  assert.match(html, /href="docs\/"/);
  assert.match(html, /https:\/\/haseeb-heaven\.github\.io\/awesome-c-plus\/showcase\//);
  assert.doesNotMatch(html, /href="demos\/"/, 'the demos page moved to the awesome-c-plus showcase');
  assert.ok(!fs.existsSync(path.join(root, 'demos')), 'website/demos must not exist in c-plus');
  assert.match(html, /The safest next version C\+\+ never shipped/);
  const version = compilerVersion();
  const links = html.match(/https:\/\/github\.com\/haseeb-heaven\/c-plus\/releases\/tag\/v[^"/]+/g) ?? [];
  assert.ok(links.length > 0, 'landing page must link a release');
  for (const link of links) {
    assert.equal(link, `https://github.com/haseeb-heaven/c-plus/releases/tag/v${version}`, `landing page must link the compiler's release, not ${link}`);
  }
});

test('docs and playground pages exist with expected content', () => {
  const docs = read('docs/index.html');
  const playground = read('playground/index.html');
  assert.match(docs, /id="install"/);
  assert.match(docs, /id="safety"/);
  assert.match(playground, /id="code-editor"/);
  assert.match(playground, /id="run-button"/);
  assert.match(playground, /id="run-menu-button"/);
  assert.match(playground, /id="run-menu"/);
  assert.match(playground, /data-action="compile"/);
  assert.match(playground, /id="compiler-args"/);
  assert.match(playground, /id="stdin-input"/);
  assert.match(playground, /id="new-button"/);
  assert.match(playground, /id="save-button"/);
  assert.match(playground, /id="output"/);
  assert.match(playground, /id="example-select"/);
});

test('showcase lists every application and game and nothing that is a library or demo', () => {
  const html = read('index.html');
  const manifest = loadManifest();
  const projects = showcaseProjects(manifest);
  assert.ok(projects.length > 0, 'manifest must list the showcased apps and games');

  const forbidden = [
    'catatui', 'clsp', 'cflex', 'cbison', 'cshell-parser', 'csql-parser', 'ctreesitter',
    'cpython', 'ccplus', 'cplus-anything', 'cwasm', 'last-drop', 'sewing-pattern'
  ];
  for (const project of projects) {
    assert.ok(!forbidden.includes(project.slug), 'libraries, frameworks and demos are not showcased: ' + project.slug);
    assert.ok(project.tags.some((tag) => tag === 'apps' || tag === 'games'), project.slug + ' must be tagged as an app or a game');
    assert.ok(project.folder.startsWith('apps/') || project.folder.startsWith('games/'), project.slug + ' needs an apps/ or games/ folder');
  }
  for (const slug of ['last-drop', 'sewing-pattern', 'catatui', 'cplus-anything']) {
    assert.ok(!html.includes(slug), 'the landing page must not mention ' + slug);
    assert.ok(!fs.existsSync(path.join(root, 'assets', 'showcase', `${slug}.png`)), slug + ' must not ship a showcase screenshot');
  }

  assert.equal(buildIndex(html, manifest), html, 'index.html showcase is stale; run node website/scripts/render-showcase.mjs');
  assert.ok(html.includes(MARKERS.countStart) && html.includes(MARKERS.countEnd), 'showcase heading needs count markers');

  const start = html.indexOf('id="showcase"');
  const end = html.indexOf('id="examples"');
  assert.ok(start > 0 && end > start, 'showcase section must sit between showcase and examples');
  const section = html.slice(start, end);
  const heading = section.match(/<h2>([\s\S]*?)<\/h2>/)[1].replace(MARKERS.countStart, '').replace(MARKERS.countEnd, '').trim();
  assert.equal(heading, `${projects.length} apps &amp; games built in C+`, 'heading count must match the rendered cards');

  const cards = section.split('<article').slice(1);
  assert.equal(cards.length, projects.length, 'showcase must show one card per manifest project');
  assert.equal(cards[0].includes('id="project-formula-cplus"'), true, 'formula-cplus leads the showcase');
  assert.ok(html.includes(MARKERS.controlsStart) && html.includes(MARKERS.controlsEnd), 'showcase needs search and category filter markers');
  const sectionForControls = html.slice(start, end);
  assert.match(sectionForControls, /id="showcase-search"/, 'catalogue needs a search input');
  assert.match(sectionForControls, /data-category="all"/, 'catalogue needs category filters');
  for (const category of ['Games 3D', 'Databases &amp; storage', 'CLI &amp; devtools', 'Editors, IDEs &amp; desktop apps']) {
    assert.ok(sectionForControls.includes(`data-category="${category}"`), 'missing category filter: ' + category);
  }
  assert.ok(projects.some((p) => p.slug === 'cody'), 'cody (which replaced smoo) must be showcased');
  assert.ok(!projects.some((p) => p.slug === 'smoo'), 'smoo was renamed to cody and must not remain');
});

test('every showcase card has a working screenshot, README, browser link and binary link', () => {
  const html = read('index.html');
  const production = showcaseProjects(loadManifest());
  const start = html.indexOf('id="showcase"');
  const end = html.indexOf('id="examples"');
  const section = html.slice(start, end);
  const cards = section.split('<article').slice(1);

  for (const project of production) {
    const card = cards.find((c) => c.includes(`id="project-${project.slug}"`));
    assert.ok(card, 'missing showcase card for ' + project.slug);
    assert.ok(project.summary && project.tags.length > 0, project.slug + ' needs a summary and tags');
    assert.ok(project.screenshotAlt, project.slug + ' needs screenshot alt text');

    const shot = card.match(/<img class="showcase-shot" src="assets\/showcase\/([^"]+)"/);
    assert.ok(shot, 'card needs a screenshot: ' + project.slug);
    assert.equal(shot[1], project.screenshot);
    assert.ok(fs.existsSync(path.join(root, 'assets', 'showcase', shot[1])), 'missing screenshot asset: ' + shot[1]);

    const readme = `https://github.com/haseeb-heaven/awesome-c-plus/blob/develop/${project.folder}/README.md`;
    assert.ok(card.includes(`href="${readme}"`), 'card needs a README link: ' + project.slug);

    if (project.browserApp) {
      assert.ok(
        card.includes(`href="https://haseeb-heaven.github.io/awesome-c-plus/?app=${project.browserApp}"`),
        'card must link its live browser demo: ' + project.slug
      );
    }
    if (project.releaseAsset) {
      assert.ok(
        card.includes(`https://github.com/haseeb-heaven/awesome-c-plus/releases/download/v2.0.0/${project.releaseAsset}`),
        'card must link its release binary: ' + project.slug
      );
    }
    assert.ok(card.includes('README'), 'card needs a README link: ' + project.slug);
    assert.ok(card.includes(`href="projects/${project.slug}.html"`), 'card must link its project page: ' + project.slug);
  }

  const browserApps = [...section.matchAll(/https:\/\/haseeb-heaven\.github\.io\/awesome-c-plus\/\?app=([a-z0-9-]+)/g)].map((m) => m[1]);
  assert.deepEqual(
    browserApps.sort(),
    production.filter((p) => p.browserApp).map((p) => p.browserApp).sort(),
    'browser-play links must match the production manifest'
  );

  const doom = cards.find((card) => card.includes('id="project-doom-cplus"'));
  assert.match(doom, /href="https:\/\/haseeb-heaven\.github\.io\/awesome-c-plus\/\?app=doom"/, 'doom-cplus must be playable in the browser');
  assert.match(doom, /--wad \/path\/to\/doom1\.wad/, 'doom-cplus must keep its native run line');

  const pacman = cards.find((card) => card.includes('id="project-pacman"'));
  assert.match(pacman, /href="https:\/\/haseeb-heaven\.github\.io\/awesome-c-plus\/\?app=pacman"/, 'pacman card must point at the pacman app slug');
});

// ---------- Examples ----------

test('examples are unique and look like C+ programs', () => {
  const examples = loadExamples();
  assert.ok(Array.isArray(examples));
  assert.ok(examples.length >= 4, 'expected at least 4 examples');

  const ids = new Set();
  for (const example of examples) {
    assert.equal(typeof example.id, 'string');
    assert.ok(example.id.length > 0);
    assert.ok(!ids.has(example.id), 'duplicate example id: ' + example.id);
    ids.add(example.id);
    assert.equal(typeof example.name, 'string');
    assert.equal(typeof example.code, 'string');
    assert.match(example.code, /\bint\s+main\s*\(/, 'example needs main: ' + example.id);
    assert.doesNotMatch(example.code, /<\/?script/i);
  }
});

test('hello example uses the C+ stdlib', () => {
  const examples = loadExamples();
  const hello = examples.find((example) => example.id === 'hello');
  assert.ok(hello, 'hello example is missing');
  assert.match(hello.code, /#include "stdlib\/ctl\/string\.hp"/);
  assert.match(hello.code, /println\(/);
});

test('checked-access example uses try/catch with a bad index', () => {
  const examples = loadExamples();
  const checked = examples.find((example) => example.id === 'checked-access');
  assert.ok(checked, 'checked-access example is missing');
  assert.match(checked.code, /try\s*{/);
  assert.match(checked.code, /catch\s*\(Exception/);
  assert.match(checked.code, /\.at\(/);
});

test('memory API examples cover datastack, pool, arena and their combination', () => {
  const examples = loadExamples();
  const headers = {
    'memory-datastack': /#include "stdlib\/datastack\.hp"/,
    'memory-pool': /#include "stdlib\/mempool\.hp"/,
    'memory-arena': /#include "stdlib\/arena\.hp"/,
    'memory-apis-all-in-one': /#include "stdlib\/datastack\.hp"[\s\S]*#include "stdlib\/mempool\.hp"[\s\S]*#include "stdlib\/arena\.hp"/
  };
  for (const [id, header] of Object.entries(headers)) {
    const example = examples.find((item) => item.id === id);
    assert.ok(example, id + ' example is missing');
    assert.match(example.name, /^Memory API:/, id + ' needs a descriptive title');
    assert.match(example.code, header, id + ' must include its memory API header');
    assert.match(example.code, /Expected stdout \(exact\):/, id + ' must document its exact stdout');
    assert.equal(typeof example.source, 'string');
    assert.ok(example.source.length > 0, id + ' needs a source note');
  }

  const datastack = examples.find((item) => item.id === 'memory-datastack');
  assert.match(datastack.code, /datastack<int>/);
  assert.match(datastack.code, /\.allocate\(\)/);
  assert.match(datastack.code, /\.deallocate\(/);

  const pool = examples.find((item) => item.id === 'memory-pool');
  assert.match(pool.code, /pool<int>/);
  assert.match(pool.code, /\.allocate\(\)/);
  assert.match(pool.code, /\.deallocate\(/);

  const arena = examples.find((item) => item.id === 'memory-arena');
  assert.match(arena.code, /\barena\b/);
  assert.match(arena.code, /\.allocate\(/);
  assert.match(arena.code, /\.reset\(\)/);
});

// ---------- Config and preview mode ----------

test('WASM config uses the documented entry path and stays off without compiler.js', () => {
  const sandbox = loadInWindow('playground/wasm-config.js');
  const config = sandbox.window.CPLUS_WASM_CONFIG;
  assert.equal(config.entry, './cplus-wasm/compiler.js');
  if (fs.existsSync(path.join(playgroundDir, 'cplus-wasm', 'compiler.js'))) {
    assert.equal(config.enabled, true, 'WASM mode must be on when compiler.js is present');
  } else {
    assert.equal(config.enabled, false, 'WASM mode must be off while compiler.js is missing');
  }
});

test('preview mode returns a placeholder and does not claim success', async () => {
  const sandbox = loadInWindow('playground/wasm-config.js');
  sandbox.window.CPLUS_WASM_CONFIG = {
    enabled: false,
    entry: sandbox.window.CPLUS_WASM_CONFIG.entry
  };
  vm.runInContext(
    read('playground/compiler-adapter.js'),
    sandbox,
    { filename: 'playground/compiler-adapter.js' }
  );

  const mode = await sandbox.window.CPlusCompiler.getMode();
  assert.equal(mode, 'preview');

  const result = await sandbox.window.CPlusCompiler.run('int main(void) { return 0; }');
  assert.equal(result.preview, true);
  assert.equal(result.success, false);
  assert.equal(result.exitCode, null);
  assert.equal(result.stdout, '');
  assert.match(result.stderr, /not bundled/);
  assert.match(result.stderr, /NOT compiled or executed/);
});

// ---------- Real compiler adapter contract ----------

function makeAdapterWithCompiler(compilerFactory, config = { enabled: true }) {
  const windowObj = {
    CPLUS_WASM_CONFIG: {
      enabled: config.enabled,
      entry: config.entry || './cplus-wasm/compiler.js'
    }
  };

  const sandbox = {
    window: windowObj,
    console,
    Promise,
    Error,
    String,
    Boolean,
    Object,
    Array,
    document: {
      createElement(tagName) {
        return { tagName, src: '', async: false, onload: null, onerror: null };
      },
      head: {
        appendChild(script) {
          sandbox.window.createCPlusCompiler = compilerFactory;
          if (typeof script.onload === 'function') {
            script.onload();
          }
        }
      }
    }
  };
  sandbox.window.window = sandbox.window;
  vm.createContext(sandbox);
  vm.runInContext(
    read('playground/compiler-adapter.js'),
    sandbox,
    { filename: 'playground/compiler-adapter.js' }
  );
  return sandbox.window.CPlusCompiler;
}

test('adapter forwards a synchronous object result from run()', async () => {
  const compilerApi = makeAdapterWithCompiler(() => ({
    run(source) {
      assert.match(source, /int main/);
      return { success: true, exitCode: 0, stdout: 'Hello from C+\n', stderr: '' };
    }
  }));

  const result = JSON.parse(JSON.stringify(await compilerApi.run('int main(void) { return 0; }')));
  assert.deepEqual(result, {
    preview: false,
    success: true,
    exitCode: 0,
    stdout: 'Hello from C+\n',
    stderr: ''
  });
});

test('adapter awaits a Promise result from run()', async () => {
  const compilerApi = makeAdapterWithCompiler(() => ({
    async run() {
      return { success: true, exitCode: 0, stdout: 'async ok\n', stderr: '' };
    }
  }));

  const result = await compilerApi.run('int main(void) { return 0; }');
  assert.equal(result.preview, false);
  assert.equal(result.success, true);
  assert.equal(result.stdout, 'async ok\n');
});

test('adapter treats a string result as stdout with exit code 0', async () => {
  const compilerApi = makeAdapterWithCompiler(() => ({
    run() {
      return 'plain output';
    }
  }));

  const result = JSON.parse(JSON.stringify(await compilerApi.run('int main(void) { return 0; }')));
  assert.deepEqual(result, {
    preview: false,
    success: true,
    exitCode: 0,
    stdout: 'plain output',
    stderr: ''
  });
});

test('adapter supports compileAndRun() as an alias', async () => {
  const compilerApi = makeAdapterWithCompiler(() => ({
    compileAndRun() {
      return { success: true, exitCode: 0, stdout: 'alias ok\n', stderr: '' };
    }
  }));

  const result = await compilerApi.run('int main(void) { return 0; }');
  assert.equal(result.success, true);
  assert.equal(result.stdout, 'alias ok\n');
});

test('adapter reports compiler errors with a non-zero exit code', async () => {
  const compilerApi = makeAdapterWithCompiler(() => ({
    run() {
      return { success: false, exitCode: 2, stdout: '', stderr: 'compile error\n' };
    }
  }));

  const result = await compilerApi.run('int main(void) { return 0; }');
  assert.equal(result.preview, false);
  assert.equal(result.success, false);
  assert.equal(result.exitCode, 2);
  assert.equal(result.stderr, 'compile error\n');
});

test('adapter falls back to preview when the compiler script has no factory', async () => {
  const compilerApi = makeAdapterWithCompiler(undefined);
  const result = await compilerApi.run('int main(void) { return 0; }');
  assert.equal(result.preview, true);
});

// ---------- Real WASM compiler presence check ----------

const wasmEntry = path.join(playgroundDir, 'cplus-wasm', 'compiler.js');

if (fs.existsSync(wasmEntry)) {
  test('real WASM compiler entry defines createCPlusCompiler', () => {
    const source = fs.readFileSync(wasmEntry, 'utf8');
    assert.match(source, /createCPlusCompiler/);
  });
} else {
  skipped++;
  console.log('SKIP real C+ WASM compiler runtime test: playground/cplus-wasm/compiler.js is not present');
}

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

console.log('\nwebsite playground tests: ' + passed + ' passed, ' + skipped + ' skipped, 0 failed');
