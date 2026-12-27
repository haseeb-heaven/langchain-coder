# C+ website and playground

Static website and browser playground for the C+ (C Plus) language.

- Live site: <https://haseeb-heaven.github.io/c-plus/>
- GitHub repo: <https://github.com/haseeb-heaven/c-plus>
- License: MIT
- Site stack: plain HTML, CSS, and JavaScript. No build step.
- Playground editor: CodeMirror 5.65.16, vendored locally under `playground/vendor/codemirror/` (MIT).
- Theme: dark by default with a light/dark toggle, saved preference, scroll progress bar, and reveal animations.
- Compiler status: real C+ WebAssembly pipeline. The playground compiles and runs C+ in the browser.

## File tree

```
website/
├── .nojekyll
├── README.md
├── index.html                      # Landing page
├── showcase.projects.json          # Showcase manifest: the ONE metadata source for which applications/games are listed
├── catalog.json                    # Generated: per-project catalogue data (benchmark, tests, platform, releases, screenshots)
├── projects/<slug>.html            # Generated: one page per showcased project
├── scripts/
│   ├── render-showcase.mjs         # Rebuilds the #showcase cards, search/filter controls and heading count from the manifest
│   └── build-catalog.mjs           # Generates catalog.json + projects/*.html from the manifest + an awesome-c-plus checkout
├── assets/
│   ├── favicon.svg
│   ├── logo.svg
│   ├── main.js                     # Mobile nav, reveal animation, copy buttons
│   └── styles.css                  # Shared dark theme
├── docs/
│   └── index.html                  # /docs page
└── playground/
    ├── index.html                  # /playground page (Run/Compile + Visualize)
    ├── README.md                   # Playground and visualizer docs, supported subset
    ├── playground.css
    ├── playground.js               # Editor, examples, Run, terminal, visualizer UI
    ├── visualizer.js               # Teaching-subset interpreter and step tracer
    ├── examples.js                 # Preloaded C+ snippets (incl. Visualizer: examples)
    ├── wasm-config.js              # Set enabled: true when WASM is added
    ├── compiler-adapter.js         # Preview stub + real WASM bridge
    ├── cplus-wasm/
    │   └── cplus-wasm/            # Real C+ WebAssembly compiler bundle
    └── vendor/codemirror/          # CodeMirror 5.65.16 (MIT)
├── tests/
│   ├── playground.test.mjs         # Website, examples, adapter tests
│   ├── catalog.test.mjs            # Showcase catalogue + generated project page tests
│   ├── visualizer.test.mjs         # Code visualizer interpreter and UI wiring tests
│   └── compiler-examples.test.mjs  # Native compiler tests for playground examples
```

CI test: `.github/workflows/website-tests.yml`

## Run locally

From the repository root:

```sh
python3 -m http.server 8000 --directory website
```

Open:

- <http://localhost:8000/> — landing page
- <http://localhost:8000/docs/> — docs
- <http://localhost:8000/playground/> — playground

All links are relative, so the site works at a domain root and under the GitHub Pages project subpath `https://haseeb-heaven.github.io/c-plus/`.

## Showcase catalogue and project pages

`website/showcase.projects.json` is the single metadata source for the showcase: it lists only applications and games (libraries, frameworks, parsers and demos stay out), with the summary, tags/category, screenshot, `browserApp` and `releaseAsset` fields.

Regenerate the landing-page cards, search box and category filters (no awesome-c-plus checkout needed):

```sh
node website/scripts/render-showcase.mjs
```

Regenerate `website/catalog.json` and the static pages under `website/projects/` from the manifest plus an awesome-c-plus checkout (default `../awesome-c-plus`, or pass `--awesome <dir>` / set `AWESOME_CPLUS_DIR`):

```sh
node website/scripts/build-catalog.mjs
node website/scripts/build-catalog.mjs --check   # exit 1 when the committed catalogue is stale
```

Each project page shows the screenshot gallery, README description, platform availability (macOS/Linux/Windows/WASM), release download links, build instructions, the test suite (files, count, command), the headline benchmark with its verdict and the source link. The generator reads the awesome-c-plus root README benchmark/release tables, `docs/PLATFORM_SUPPORT_MATRIX.md`, `docs/screenshots/<slug>/`, the project README and `tests/<slug>/`, so counts and screenshots stay in sync instead of being duplicated by hand.

## Playground behavior

- Preloaded examples: Hello World (C+ stdlib), Checked access contract, RAII `drop()`, Zero-heap containers.
- Shortcuts: `Ctrl+Enter`, `Cmd+Enter`, or `F9` runs the selected action.
- The Run dropdown supports `Run` (compile + execute) and `Compile` (compile to WebAssembly only).
- The Args box passes extra compiler arguments (for example `-O3 -DFOO=1`) to the browser compile stage; unsupported args are ignored with a note.
- The playground compiles and runs real C+ source in the browser.
- The source is never faked; stdout, stderr, diagnostics, and exit code are real.
- **Visualize** (beside Run) runs the program through a small JavaScript C/C+ teaching-subset interpreter that records one snapshot per step: current source line, variables in scope, call stack (functions, arguments, locals) and output so far. Use Start/Prev/Play/Next/End, or the left/right arrow keys outside the editor, to step through the trace. A program outside the subset shows a clear "outside the supported C+ subset" message naming the construct and line (use Run for those) rather than incorrect state. See [`playground/README.md`](playground/README.md) for the exact supported/unsupported list and limits.

## Run website tests

From the repository root:

```sh
node website/tests/playground.test.mjs
node website/tests/catalog.test.mjs
node website/tests/visualizer.test.mjs
node website/tests/compiler-examples.test.mjs
node website/tests/compiler-wasm.test.mjs
```

The playground tests check the static pages, preloaded examples, the adapter contract (`run`, `compileAndRun`, Promise and string results, and error results), and the real WebAssembly compiler behavior. The visualizer tests trace scalars, arrays, strings, control flow, functions, recursion and output; check unsupported/syntax/runtime errors and the step/call-depth limits; and verify the page wires Visualize beside Run with no external assets.

## Code visualizer (Visualize mode)

The Visualize button opens a step-through view next to the terminal: highlighted source line, call stack with arguments and locals, variables in scope, and output so far. It is deliberately implemented as a small C/C+ teaching-subset interpreter in `playground/visualizer.js`, not as a debugger for the native or WebAssembly compiler, so it works without observing WASM internals and never reports values it did not compute.

- Supported: scalars (`int`, `float`, `double`, `char`, `bool`, integer variants), 1D/2D arrays, `char` arrays and `char *` strings, arithmetic/comparison/logical/bitwise/conditional expressions, `if`/`else`, `for`, `while`, `do`/`while`, `break`/`continue`, functions with arguments and return values, recursion, `printf`/`puts`/`putchar`, C+ `print`/`println` with `{}`, `strlen`, `abs`, and object-like `#define`.
- Unsupported (reported with a clear message, never guessed): non-string pointers, structs/classes/enums/unions/typedefs, C+ stdlib types, switch, goto, try/catch, global variables, `main` with arguments, input/file/dynamic-allocation functions, function-like macros, string comparison and 3D+ arrays.
- Bounded: 20,000 steps, 200 nested calls, 200,000 output characters per run.

Full details and examples: [`playground/README.md`](playground/README.md).

The compiler example tests use the native compiler (`./build/c+` or `CPLUS_BIN`) to compile and run every preloaded playground example, check a standard C-compatible program, check RAII cleanup, compile-time bounds rejection, syntax/type errors, repeated runs, and exit codes. They skip cleanly when the native compiler is not built.

## Real C+ WebAssembly compiler

The compiler bundle is in [`playground/cplus-wasm/`](playground/cplus-wasm/). It exposes an ES module at:

```js
import createCPlusCompiler from "./playground/cplus-wasm/compiler.js";
```

See [`playground/cplus-wasm/README.md`](playground/cplus-wasm/README.md) for the pipeline and files. The adapter supports the same result shapes as before, including Promise results, string stdout, `compileAndRun()`, and explicit exit codes.

## Deploy to GitHub Pages

The workflow is `.github/workflows/pages.yml`. It uploads the `website/` folder as a static Pages artifact.

One-time setup on GitHub:

1. Open repository **Settings → Pages**.
2. Set **Build and deployment → Source** to **GitHub Actions**.
3. Save.

Deploy from the repository root:

```sh
git add website .github/workflows/pages.yml
git commit -m "docs: add C+ website and playground"
git push origin website
```

The workflow runs on push to `website`, `alpha-version`, or `main` when `website/**` changes. You can also start it from **Actions → pages → Run workflow**.

Live URLs:

- Home: `https://haseeb-heaven.github.io/c-plus/`
- Docs: `https://haseeb-heaven.github.io/c-plus/docs/`
- Playground: `https://haseeb-heaven.github.io/c-plus/playground/`

If the repo is renamed or moved to an organization, the same workflow and relative links work at the new subpath, for example `https://<org>.github.io/<repo>/playground/`.
