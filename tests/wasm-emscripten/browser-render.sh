#!/bin/sh
# Real-browser render check for --target=wasm32-emscripten.
#
# Builds probes/gfx_sdl3_pixels.cp into an Emscripten page, serves it from a
# local HTTP server (file:// cannot load the module), opens it in headless
# Chrome and reads the pixel values the program drew and read back from the
# canvas. Passes when the page reports the rectangle colour (200,60,30) inside
# and the clear colour (16,24,32) outside.
#
# Usage: CPLUS_BIN=build/c+ sh tests/wasm-emscripten/browser-render.sh
# Requires: Chrome at $CHROME (default: /Applications/Google Chrome.app/...),
# python3 and an http.server-capable host. Reports UNSUPPORTED and exits 0 when
# the browser or Emscripten toolchain is unavailable.

set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
CHROME=${CHROME:-"/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"}
OUT=${WASM_EMSCRIPTEN_OUT:-"$ROOT/tests/out/wasm-emscripten"}/browser
PORT=${BROWSER_RENDER_PORT:-8791}

if [ ! -x "$CPLUS" ]; then
  echo "error: c+ compiler not found at $CPLUS" >&2
  exit 1
fi
if [ ! -x "$CHROME" ]; then
  echo "BROWSER_RENDER UNSUPPORTED chrome not found at $CHROME"
  exit 0
fi
if ! "$CPLUS" --print-target-capabilities=wasm32-emscripten | grep -q "status: supported"; then
  echo "BROWSER_RENDER UNSUPPORTED wasm32-emscripten toolchain unavailable"
  exit 0
fi

rm -rf "$OUT"
mkdir -p "$OUT/site"
if ! "$CPLUS" --target=wasm32-emscripten \
    "$ROOT/tests/wasm-emscripten/probes/gfx_sdl3_pixels.cp" \
    -o "$OUT/site/gfx_sdl3_pixels.html" >"$OUT/build.log" 2>&1; then
  echo "BROWSER_RENDER FAIL build: $(tail -1 "$OUT/build.log")"
  exit 1
fi

python3 -m http.server "$PORT" --directory "$OUT/site" >/dev/null 2>&1 &
SRV=$!
sleep 1
timeout 120 "$CHROME" --headless=new --no-sandbox --disable-gpu-sandbox \
  --enable-unsafe-swiftshader --user-data-dir="$OUT/profile" \
  --virtual-time-budget=15000 --dump-dom \
  "http://127.0.0.1:$PORT/gfx_sdl3_pixels.html" >"$OUT/dom.html" 2>"$OUT/chrome.log"
kill $SRV 2>/dev/null
wait $SRV 2>/dev/null

if grep -q "RENDER inside=200,60,30 bg=16,24,32" "$OUT/dom.html"; then
  echo "BROWSER_RENDER PASS inside=200,60,30 bg=16,24,32"
  exit 0
fi
title=$(grep -o '<title>[^<]*' "$OUT/dom.html" | head -1)
echo "BROWSER_RENDER FAIL rendered pixels not observed (${title:-no title})"
exit 1
