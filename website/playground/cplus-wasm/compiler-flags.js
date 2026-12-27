/* Fixed Clang cc1 and wasm-ld link arguments for the playground pipeline. */
// The linked module's linear memory carries this hard maximum, so memory.grow
// fails at the engine instead of growing until the host process runs out.
export const GUEST_MEMORY_BYTES = 64 * 1024 * 1024;
export const GUEST_MEMORY_MIN_BYTES = 1024 * 1024;
export const GUEST_MEMORY_MAX_BYTES = 256 * 1024 * 1024;

// Same fixed C flags as the native compiler's wasm lowering path.
export const CC1_ARGS = [
  '-cc1',
  '-triple', 'wasm32-unknown-wasi',
  '-emit-obj',
  '-dumpdir', 'a-',
  '-disable-free',
  '-clear-ast-before-backend',
  '-disable-llvm-verifier',
  '-discard-value-names',
  '-main-file-name', 'main.c',
  '-mrelocation-model', 'static',
  '-mframe-pointer=none',
  '-ffp-contract=on',
  '-fno-rounding-math',
  '-mconstructor-aliases',
  '-target-feature', '+exception-handling',
  '-target-feature', '+multivalue',
  '-target-feature', '+reference-types',
  '-exception-model=wasm',
  '-target-cpu', 'generic',
  '-fvisibility=hidden',
  '-debugger-tuning=gdb',
  '-fdebug-compilation-dir=/',
  '-fcoverage-compilation-dir=/',
  '-resource-dir', 'lib/clang/20',
  '-D', 'CPLUS=1',
  '-D', 'CPLUS_SAFE=1',
  '-I', '/cplus/runtime/include',
  '-I', '/cplus/sdk',
  '-I', '/cplus/third_party/ctl',
  '-D', 'STDLIB_DATASTACK_RESERVE=(512u*1024u)',
  '-D', 'CPLUS_STL_STRING_RESERVE=(64u*1024u)',
  '-D', 'STDLIB_ARENA_RESERVE=(1024u*1024u)',
  '-internal-isystem', 'lib/clang/20/include',
  '-internal-isystem', '/include/wasm32-wasi',
  '-internal-isystem', '/include',
  '-O1',
  '-Wno-unused-parameter',
  '-Wno-unused-variable',
  '-Wno-unused-function',
  '-Wno-unused-but-set-variable',
  '-Wno-unknown-attributes',
  '-Wno-shift-count-overflow',
  '-Wno-constant-conversion',
  '-std=gnu17',
  '-ferror-limit', '19',
  '-fgnuc-version=4.2.1',
  '-fskip-odr-check-in-gmf',
  '-mllvm', '-wasm-enable-sjlj',
  '-o', '/tmp/cplus-main.o',
  '-x', 'c',
  'main.c'
];

export const LINK_ARGS = [
  '-m', 'wasm32',
  '-L/lib/wasm32-wasi',
  '/lib/wasm32-wasi/crt1.o',
  '/tmp/cplus-main.o',
  '/tmp/cplus-runtime.wasmobj',
  '/tmp/cplus-datastack-tls.wasmobj',
  '/tmp/cplus-mman.o',
  '-lc',
  'lib/clang/20/lib/wasm32-unknown-wasi/libclang_rt.builtins.a',
  '-lsetjmp',
  '-lm',
  '-o', '/tmp/cplus-main.wasm'
];
