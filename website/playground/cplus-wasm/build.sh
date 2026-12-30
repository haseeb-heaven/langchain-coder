#!/usr/bin/env bash
#
# Rebuild the C+ lowering frontend that the browser playground loads.
#
#   ./website/playground/cplus-wasm/build.sh          # rebuild in place
#   ./website/playground/cplus-wasm/build.sh --check   # verify the bundle is current
#
# The frontend is the LLVM-free part of the C+ compiler: the rewriter plus the
# static-bounds, non-null and RAII lowering passes from compiler/.  It is
# compiled to WebAssembly with Emscripten and shipped together with its
# JavaScript glue, so the two artefacts must always be rebuilt (and committed)
# as a pair.
#
# What this script CAN regenerate
#   cplus-frontend.js            Emscripten ES-module glue
#   cplus-frontend.<tag>.wasm    the lowering frontend itself ($wasm_tag below)
#   cplus-sdk.js                 the embedded stdlib/runtime/CTL header tables
#                                (build-assets.mjs; they follow stdlib/ and
#                                runtime/include/, not the lowering passes)
#
# It rewrites build-manifest.json with the toolchain versions, a SHA-256 for
# every lowering source, and the hashes of the artefacts.  `--check` re-hashes
# everything (sources and SDK headers included) and fails when the committed
# bundle no longer matches the tree - that is how a stale playground is caught.
#
# What it CANNOT regenerate (hash-verified only, see build-manifest.json)
#   vendor/browsercc/clang.wasm, vendor/browsercc/lld.wasm
#       LLVM/LLD built for wasm32-wasi by the upstream browsercc project.
#       They are not built from this repository and no wasi-sdk/LLVM wasm
#       cross toolchain is required or installed here.
#   sysroot.tar
#       wasm32-wasi sysroot taken from a wasi-sdk release.
#   cplus-runtime.wasmobj, mman-shim.wasmobj, safelibs-shim.wasmobj,
#   datastack-tls.wasmobj
#       Runtime objects for wasm32-wasi, built from runtime/ and src/ with
#       clang --target=wasm32-wasi against sysroot.tar.  Their sources change
#       with runtime work, not with lowering work; rebuild them with clang,
#       never with emcc, and record the new hashes in build-manifest.json.
#
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "$here/../../.." && pwd)"
manifest="$here/build-manifest.json"

# The wasm sidecar name is the cache-buster for the binary: the browser fetches
# it by plain path (no query string), so a rebuild that changes the module must
# ship under a new name.  Bump this tag whenever the wasm changes, and bump the
# `?v=` query on the `cplus-frontend.js` import in compiler.js with it.
wasm_tag="${CPLUS_WASM_TAG:-v43}"

# Explicit source list: the same translation units the native `cplus_core`
# target compiles for lowering, minus everything that needs LLVM/Clang headers
# (Driver.cpp, SourceManager.cpp, the AST passes) and minus SemaCPlus.cpp,
# which the rewriter does not call.
sources=(
  "$here/src/frontend.cpp"
  "$repo/compiler/Diagnostics.cpp"
  "$repo/compiler/Sema/CPlusLexer.cpp"
  "$repo/compiler/Sema/CPlusRewriter.cpp"
  "$repo/compiler/Sema/StlTemplateLowering.cpp"
  "$repo/compiler/Sema/RaiiLowering.cpp"
  "$repo/compiler/Sema/StaticBoundsCheck.cpp"
  "$repo/compiler/Sema/NonNullCheck.cpp"
  "$repo/compiler/Sema/SourceLifetimeCheck.cpp"
  "$repo/compiler/Sema/SourceEscapeCheck.cpp"
  "$repo/compiler/Sema/SourceBorrowCheck.cpp"
)

include_dirs=(
  "$repo/compiler"
  "$repo/runtime/include"
)

# --- symbol surface the browser adapter calls (cplus-lowering.js, compiler.js).
exported_functions=(
  _malloc _free
  _cplus_clear_external _cplus_register_class _cplus_register_resource
  _cplus_lower _cplus_lowered _cplus_diagnostics _cplus_classes
  _cplus_resources _cplus_error_count _cplus_warning_count
)
exported_runtime=(
  ccall cwrap UTF8ToString lengthBytesUTF8 stringToUTF8 HEAPU8
)

if [[ "${1:-}" == "--check" ]]; then
  exec node "$here/bundle-manifest.mjs" check
fi

command -v em++ >/dev/null || { echo "em++ (Emscripten) not found on PATH" >&2; exit 1; }

echo "==> embedding SDK headers"
node "$here/build-assets.mjs"

emcc_version="$(emcc --version | head -1)"
emcc_llvm="$(emcc -v 2>&1 | sed -n 's/^clang version \(.*\)$/clang \1/p' | head -1)"
node_version="$(node --version)"

echo "==> emcc: $emcc_version"
echo "==> node: $node_version"

# -O2 keeps the bundle small; -fno-rtti matches the native target (no
# dynamic_cast/typeid in the lowering passes).  C++ exceptions stay enabled:
# the rewriter uses std::stoll/std::stoull with catch handlers.  em++ (not
# emcc) links the C++ standard library, which the rewriter needs.
nice -n 10 em++ \
  -std=c++20 \
  -O2 \
  -fno-rtti \
  "${include_dirs[@]/#/-I}" \
  "${sources[@]}" \
  -o "$here/cplus-frontend.$wasm_tag.js" \
  -sMODULARIZE=1 \
  -sEXPORT_ES6=1 \
  -sEXPORT_NAME=Module \
  -sALLOW_MEMORY_GROWTH=1 \
  -sINITIAL_MEMORY=16777216 \
  -sEXPORTED_FUNCTIONS="$(printf '%s,' "${exported_functions[@]}" | sed 's/,$//')" \
  -sEXPORTED_RUNTIME_METHODS="$(printf '%s,' "${exported_runtime[@]}" | sed 's/,$//')"

# Emscripten derives the sidecar name from the output name, so the build writes
# cplus-frontend.<tag>.js + cplus-frontend.<tag>.wasm and the glue is committed
# as cplus-frontend.js.  Superseded sidecars are removed so the bundle never
# ships two versions of the module.
mv "$here/cplus-frontend.$wasm_tag.js" "$here/cplus-frontend.js"
for stale in "$here"/cplus-frontend.v*.wasm; do
  [[ -e "$stale" ]] || continue
  [[ "$stale" == "$here/cplus-frontend.$wasm_tag.wasm" ]] && continue
  echo "==> removing superseded $(basename "$stale")"
  rm -f "$stale"
done

echo "==> wrote cplus-frontend.js ($(wc -c < "$here/cplus-frontend.js" | tr -d ' ') B)"
echo "==> wrote cplus-frontend.$wasm_tag.wasm ($(wc -c < "$here/cplus-frontend.$wasm_tag.wasm" | tr -d ' ') B)"

BUNDLE_TOOLCHAIN="$emcc_version|$emcc_llvm|node $node_version" \
  exec node "$here/bundle-manifest.mjs" write
