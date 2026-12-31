#!/bin/sh
# Browser (Emscripten) target conformance suite.
#
# Builds a C+ program and one probe per stdlib graphics/GUI header with
# `--target=wasm32-emscripten` (Emscripten toolchain: SDL3 + emdawnwebgpu
# ports), executes the pure-logic modules under node, and checks the target
# contract (capabilities, missing-toolchain diagnostics, rejected options).
# A probe that only links is reported as LINK (browser DOM required); it is
# never counted as a run.
#
# Usage: CPLUS_BIN=build/c+ sh tests/wasm-emscripten/run.sh
# Prints one summary line: WASM_EMSCRIPTEN <cases> <pass> <fail> <link_only>

set -u

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
. "$ROOT/scripts/portable_timeout.sh"
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
NODE=${NODE:-node}
OUT=${WASM_EMSCRIPTEN_OUT:-"$ROOT/tests/out/wasm-emscripten"}

PASS=0
FAIL=0
LINK_ONLY=0
UNSUPPORTED=0
FAILED=""

pass() { PASS=$((PASS + 1)); printf '  PASS %s\n' "$1"; }
link_only() { LINK_ONLY=$((LINK_ONLY + 1)); printf '  LINK %s (%s)\n' "$1" "$2"; }
unsupported() { UNSUPPORTED=$((UNSUPPORTED + 1)); printf '  UNSUPPORTED %s (%s)\n' "$1" "$2"; }
fail() {
  FAIL=$((FAIL + 1))
  FAILED="$FAILED
  - $1: $2"
  printf '  FAIL %s (%s)\n' "$1" "$2"
}

rm -rf "$OUT"
mkdir -p "$OUT/probes" "$OUT/ext"
printf '{"type":"commonjs"}\n' >"$OUT/package.json"

if [ ! -x "$CPLUS" ]; then
  echo "error: c+ compiler not found at $CPLUS" >&2
  exit 1
fi
if ! command -v "$NODE" >/dev/null 2>&1; then
  echo "error: node is required to run the wasm modules (set NODE=...)" >&2
  exit 1
fi

# --- target reporting and toolchain availability ---------------------------
if "$CPLUS" --print-targets | grep -q "wasm32-emscripten"; then
  pass "print-targets"
else
  fail "print-targets" "wasm32-emscripten missing"
fi

CAPS="$OUT/caps.txt"
"$CPLUS" --print-target-capabilities=wasm32-emscripten >"$CAPS" 2>"$OUT/caps.err"
if grep -q "target: wasm32-emscripten" "$CAPS"; then
  pass "print-target-capabilities"
else
  fail "print-target-capabilities" "missing capability report"
fi
if "$CPLUS" --print-target-capabilities=wasm32-emscripten --format=json \
     >"$OUT/caps.json" 2>"$OUT/caps.json.err"; then
  if "$NODE" -e "JSON.parse(require('fs').readFileSync('$OUT/caps.json','utf8'))" \
       2>/dev/null; then
    pass "print-target-capabilities-json"
  else
    fail "print-target-capabilities-json" "invalid JSON"
  fi
else
  fail "print-target-capabilities-json" "non-zero exit"
fi

if ! grep -q "status: supported" "$CAPS"; then
  reason=$(grep '^reason:' "$CAPS" | head -1)
  unsupported "toolchain" "${reason:-Emscripten toolchain unavailable}"
  printf 'WASM_EMSCRIPTEN %d %d %d %d\n' \
    "$((PASS + FAIL + LINK_ONLY + UNSUPPORTED))" "$PASS" "$FAIL" "$LINK_ONLY"
  exit 0
fi

# --- negative configuration diagnostics ------------------------------------
check_reject() {
  label=$1; needle=$2
  shift 2
  "$@" >"$OUT/$label.log" 2>&1; rc=$?
  if [ "$rc" = 0 ]; then
    fail "$label" "accepted an unsupported configuration"
  elif grep -q "$needle" "$OUT/$label.log"; then
    pass "$label"
  else
    fail "$label" "expected '$needle', got: $(head -1 "$OUT/$label.log")"
  fi
}
SRC="$ROOT/tests/wasm/cases/basic.cp"
check_reject "missing-toolchain" "toolchain unavailable" \
  env CPLUS_EMSCRIPTEN=/nonexistent/emcc "$CPLUS" \
  --target=wasm32-emscripten "$SRC" -o "$OUT/missing.html"
check_reject "sanitizer-unsupported" "not supported for target wasm32-emscripten" \
  "$CPLUS" --sanitize=address --target=wasm32-emscripten "$SRC" -o "$OUT/san.html"
check_reject "auto-runtime-unsupported" "not supported for target wasm32-emscripten" \
  "$CPLUS" --auto-runtime --target=wasm32-emscripten "$SRC" -o "$OUT/ar.html"
check_reject "run-unsupported" "not supported for target wasm32-emscripten" \
  "$CPLUS" --target=wasm32-emscripten run "$SRC"

# --- C+ program built for the browser target, executed under node ----------
if "$CPLUS" --target=wasm32-emscripten "$SRC" -o "$OUT/probes/basic.js" \
     >"$OUT/basic.build.log" 2>&1; then
  exp_exit=$(cat "$ROOT/tests/wasm/cases/basic.exit")
  if [ -f "$OUT/probes/basic.wasm" ] && [ -f "$OUT/probes/basic.js" ]; then
    pass "basic-artifacts"
  else
    fail "basic-artifacts" "expected basic.js and basic.wasm beside the output"
  fi
  timeout 30 "$NODE" "$OUT/probes/basic.js" >"$OUT/basic.out" 2>"$OUT/basic.err"
  rc=$?
  if [ "$rc" != "$exp_exit" ]; then
    fail "basic-exit" "expected exit $exp_exit, got $rc"
  elif ! cmp -s "$OUT/basic.out" "$ROOT/tests/wasm/cases/basic.expected"; then
    fail "basic-stdout" "stdout differs from basic.expected"
  else
    pass "basic-run"
  fi
else
  fail "basic-build" "$(head -1 "$OUT/basic.build.log")"
fi

# STRICT acceptance must match the JDK-free native lowering contract.
if "$CPLUS" --strict --target=wasm32-emscripten "$SRC" \
     -o "$OUT/probes/strict_basic.js" >"$OUT/strict.log" 2>&1; then
  pass "strict-clean"
else
  fail "strict-clean" "$(head -1 "$OUT/strict.log")"
fi

# Compile-only: -c emits an object, -E emits lowered C.
if "$CPLUS" --target=wasm32-emscripten -c "$SRC" -o "$OUT/basic.o" \
     >"$OUT/compile_only.log" 2>&1 && [ -s "$OUT/basic.o" ]; then
  pass "compile-only-object"
else
  fail "compile-only-object" "$(head -1 "$OUT/compile_only.log")"
fi

# --- support objects for the vendored C libraries --------------------------
emcc=$(grep '^backend:' "$CAPS" | sed 's/^backend: //')
if [ -x "$emcc" ]; then
  (
    cd "$ROOT" || exit 1
    "$emcc" -c third_party/stb/stb_impl.c -Ithird_party/stb \
      -o "$OUT/ext/stb.o" -Wno-deprecated-declarations &&
    "$emcc" -c third_party/nuklear/nuklear_impl.c -Ithird_party/nuklear \
      -Ithird_party/stb -sUSE_SDL=3 -o "$OUT/ext/nuklear.o" &&
    "$emcc" -c third_party/miniaudio/miniaudio_impl.c -Ithird_party/miniaudio \
      -o "$OUT/ext/miniaudio.o" &&
    "$emcc" -c stdlib/nuklear/nuklear_gui_backend.c -Ithird_party/nuklear \
      -Ithird_party/stb -sUSE_SDL=3 -o "$OUT/ext/nuklear_gui_backend.o"
  ) >"$OUT/ext/build.log" 2>&1
  if [ $? -ne 0 ]; then
    fail "support-libs" "$(tail -1 "$OUT/ext/build.log")"
  else
    pass "support-libs"
  fi
else
  fail "support-libs" "emcc from capability report is not executable: $emcc"
fi

# --- per-header probes ------------------------------------------------------
# A probe is built for wasm32-emscripten. Pure-logic probes (no browser DOM)
# also execute under node and their stdout is compared with <name>.expected.
# DOM probes (SDL3 window/renderer, WebGL canvas, WebAudio) can only be
# verified in a browser, so they are reported as LINK, never as a pass.
build_probe() {
  name=$1; shift
  src="$ROOT/tests/wasm-emscripten/probes/$name.cp"
  if ! timeout 300 "$CPLUS" --target=wasm32-emscripten "$src" "$@" \
       -o "$OUT/probes/$name.js" >"$OUT/probes/$name.build.log" 2>&1; then
    fail "$name" "build: $(tail -1 "$OUT/probes/$name.build.log")"
    return 1
  fi
  return 0
}

for name in gameeng scene3d webgpu; do
  if build_probe "$name"; then
    timeout 30 "$NODE" "$OUT/probes/$name.js" >"$OUT/probes/$name.out" \
      2>"$OUT/probes/$name.err"; rc=$?
    if [ "$rc" != 0 ]; then
      fail "$name" "node exit $rc: $(tail -1 "$OUT/probes/$name.err")"
    elif ! cmp -s "$OUT/probes/$name.out" \
         "$ROOT/tests/wasm-emscripten/probes/$name.expected"; then
      fail "$name" "stdout differs from $name.expected"
    else
      pass "$name"
    fi
  fi
done

for name in input; do
  if build_probe "$name"; then
    timeout 30 "$NODE" "$OUT/probes/$name.js" >"$OUT/probes/$name.out" \
      2>"$OUT/probes/$name.err"; rc=$?
    if [ "$rc" != 0 ]; then
      fail "$name" "node exit $rc: $(tail -1 "$OUT/probes/$name.err")"
    elif ! cmp -s "$OUT/probes/$name.out" \
         "$ROOT/tests/wasm-emscripten/probes/$name.expected"; then
      fail "$name" "stdout differs from $name.expected"
    else
      pass "$name"
    fi
  fi
done

for name in window graphics gfx_sdl3 audio; do
  if build_probe "$name" "$OUT/ext/miniaudio.o"; then
    link_only "$name" "browser DOM/WebAudio required to execute"
  fi
done

if build_probe gui "$OUT/ext/nuklear.o" "$OUT/ext/stb.o"; then
  link_only "gui" "browser canvas (SDLRenderer) required to execute"
fi
if build_probe gfx_nuklear "$OUT/ext/nuklear_gui_backend.o" \
     "$OUT/ext/nuklear.o" "$OUT/ext/stb.o"; then
  link_only "gfx_nuklear" "browser canvas (SDLRenderer) required to execute"
fi

if [ "$FAIL" -gt 0 ]; then
  printf '\nFailed cases:%s\n' "$FAILED"
fi
printf 'WASM_EMSCRIPTEN %d %d %d %d\n' \
  "$((PASS + FAIL + LINK_ONLY))" "$PASS" "$FAIL" "$LINK_ONLY"
[ "$FAIL" -eq 0 ]
