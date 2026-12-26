# C+ Playground

The in-browser playground at `/playground/` has two modes:

- **Run / Compile** — compiles real C+ with the bundled WebAssembly compiler and executes it (or compiles only), showing real stdout, stderr, diagnostics and exit code.
- **Visualize** — steps through a C/C+ teaching program line by line, recording a trace and showing the highlighted source line, variables in scope, the call stack (function names, arguments and locals) and output so far at every step.

Everything runs in the page. There are no external CDN assets: CodeMirror is vendored under `vendor/codemirror/`, and the compiler and visualizer are local scripts.

## Files

```
playground/
├── index.html            # Playground page: Run/Compile and Visualize modes
├── playground.css        # Layout, visualizer panel, light/dark themes, phone layout
├── playground.js         # Editor, examples, Run/Compile, Visualize controls and rendering
├── visualizer.js         # Self-contained teaching-subset interpreter + tracer
├── examples.js           # Preloaded C+ examples, including Visualizer: examples
├── wasm-config.js        # WASM compiler entry configuration
├── compiler-adapter.js   # Preview stub + real WASM bridge
└── cplus-wasm/           # Real C+ WebAssembly compiler bundle
```

## How Visualize works (and what it is not)

Visualize **does not debug the WebAssembly binary or native compiler**. It parses and executes the source in a small interpreter written in JavaScript (`visualizer.js`) and records a snapshot after each executed statement. That is how the line highlight, variable values, call stack and partial output stay consistent at each step.

The interpreter is intentionally a teaching subset. When a program uses something outside that subset, Visualize stops and shows a clear error naming the construct and line, for example:

> This program is outside the visualizer's supported C+ subset (line 2): 'string' is not supported by the visualizer. Use Run to compile it with the real C+ compiler, or pick a visualizer example such as "Visualizer: Factorial (recursion)".

It never guesses or fakes values: reading an uninitialized variable, an out-of-bounds index, division by zero or a missing `printf` argument is reported as a runtime error, not shown as a made-up value.

## Controls

- **Visualize** (next to Run in the toolbar) traces the current editor contents and opens the Visualizer panel.
- **Start**, **Prev**, **Play/Pause**, **Next**, **End** move through the recorded steps.
- **Speed** controls playback speed.
- **Left/Right arrow keys** step backward/forward when focus is outside the editor and inputs.
- The current source line is highlighted in the editor; the panel shows **Call stack**, **Variables in scope** and **Output so far**.
- Editing the source, loading an example, or pressing Run clears the trace and hides the Visualizer panel.

Run/Compile behavior is unchanged.

## Supported subset

| Area | Supported |
| --- | --- |
| Types | `int`, `short`, `long`, `long long`, `char`, `float`, `double`, `bool`, `signed`/`unsigned` forms, `size_t` and fixed-width integer types |
| Variables | Local scalars, 1D/2D arrays, `char *` strings, `char` arrays, braced initializers (`int a[5] = {1, 2};`), string initializers |
| Expressions | Arithmetic, `%`, comparison, `&&`/`||`/`!`, bitwise and shifts, `?:`, assignments and compound assignments, `++`/`--`, casts, `sizeof` on types/variables, array indexing |
| Control flow | `if`/`else`, `for`, `while`, `do`/`while`, `break`, `continue`, `return` |
| Functions | Definitions and prototypes, scalar arguments, array parameters (aliased like C), `char *` parameters, return values, recursion |
| Output | `printf` (common flags, width, precision and `%d %i %u %x %X %o %f %e %g %c %s %%`), `puts`, `putchar`, C+ `print`/`println` with `{}` placeholders, `strlen`, `abs` |
| Preprocessor | `#include` lines are ignored; object-like `#define NAME value` macros are expanded |

## Unsupported constructs (reported, never guessed)

- Pointers other than `char *` strings; address-of (`&`), dereference (`*`), pointer arithmetic, pointer arrays.
- `struct`, `union`, `enum`, `class`, `typedef`, `auto`, templates, `using`, `new`/`delete`, member access (`.`, `->`).
- `switch`/`case`/`default`, `goto` and labels, `try`/`catch`/`throw`.
- C+ stdlib types (`string<>`, `vector<>`, `array<>`, `map<>`, `set<>`, `stack<>`, `queue<>`, `deque<>`, `list<>`, etc.) and their methods.
- Global variables; functions returning pointers; `main` with parameters (`argc`/`argv`); `main` return type other than `int`.
- Input (`scanf`, `fgets`, `getchar`, ...), file I/O, dynamic allocation (`malloc`/`calloc`/`realloc`/`free`), `system`, `rand`.
- Function-like `#define` macros and other preprocessor directives.
- String comparison/arithmetic, 3D+ arrays, multi-dimensional array parameters.

Some C behaviors are intentionally simplified or bounded: integer values are JavaScript numbers truncated per operation (no fixed-width overflow wrapping), `printf` is checked strictly, and playback is bounded by **20,000 steps**, **200 nested calls** and **200,000 output characters** to keep the page responsive. Hitting a bound stops tracing with a clear message and keeps the steps recorded so far.

## Examples

Three examples are marked **Visualizer:** in the example selector:

- `Visualizer: Factorial (recursion)` — recursion, call stack growth/shrink, return values.
- `Visualizer: Array sum (loops)` — arrays, `for`, `if` inside a loop.
- `Visualizer: FizzBuzz (if/else)` — branches and modulo.

They also compile and run with the native and WASM C+ compilers, so Run still works on them.

## Tests

From the repository root:

```sh
node website/tests/visualizer.test.mjs
node website/tests/playground.test.mjs
```

`visualizer.test.mjs` covers tracing (scalars, arithmetic, arrays, strings, control flow, functions, recursion, output), `printf` formatting, unsupported/syntax/runtime errors and the step/call-depth limits, plus static checks that the page wires the Visualize mode with no external assets.
