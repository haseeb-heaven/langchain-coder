#!/bin/sh
# C+ standard-library test suite.
#
# Usage: tests/stdlib/run_stdlib_tests.sh [pattern]
#
# Layout:
#   tests/stdlib/<name>.cp            positive/negative program
#   tests/stdlib/<name>.stdin         optional standard input
#   tests/stdlib/<name>.expected      optional expected stdout
#   tests/stdlib/multi_tu/            one program built from three TUs
#
# External libraries are compiled once here (third_party/yyjson, stb,
# miniaudio) or linked from the system (SDL3, libcurl, libuv, FFmpeg), never
# re-lowered per test.
set -u

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
OUT="$ROOT/build/stdlib-tests"
EXT="$ROOT/build/ext"
PATTERN=${1:-}
PASS=0
FAIL=0
SKIPPED=0
FAILED=""

mkdir -p "$OUT" "$EXT"
cd "$ROOT" || exit 1

if [ ! -x "$CPLUS" ]; then
  echo "error: C+ compiler not found at $CPLUS (build with cmake --build build)" >&2
  exit 1
fi

CXX=${CPLUS_CLANG:-clang}

matches() {
  [ -z "$PATTERN" ] && return 0
  case "$1" in
    *"$PATTERN"*) return 0 ;;
  esac
  return 1
}

pass() {
  PASS=$((PASS + 1))
  printf '  ok   %s\n' "$1"
}

skip() {
  SKIPPED=$((SKIPPED + 1))
  printf '  skip %s (%s)\n' "$1" "$2"
}

fail() {
  FAIL=$((FAIL + 1))
  FAILED="$FAILED
  - $1: $2"
  printf '  FAIL %s (%s)\n' "$1" "$2"
}

# --- external libraries (compiled once each) --------------------------------

build_ext() { # name source include-dir
  _lib="$EXT/lib$1.a"
  _obj="$EXT/$1.o"
  if [ -f "$_lib" ] && [ ! "$2" -nt "$_lib" ]; then
    return 0
  fi
  if ! "$CXX" -c "$2" -o "$_obj" -O2 -I"$3" >"$OUT/$1.build.log" 2>&1; then
    return 1
  fi
  ar rcs "$_lib" "$_obj"
  printf 'built external library: %s\n' "$_lib"
  return 0
}

build_ext yyjson "$ROOT/third_party/yyjson/yyjson.c" "$ROOT/third_party/yyjson" || {
  echo "error: cannot build third_party/yyjson (see $OUT/yyjson.build.log)" >&2; exit 1; }
build_ext stb "$ROOT/third_party/stb/stb_impl.c" "$ROOT/third_party/stb" || {
  echo "error: cannot build third_party/stb (see $OUT/stb.build.log)" >&2; exit 1; }
build_ext miniaudio "$ROOT/third_party/miniaudio/miniaudio_impl.c" "$ROOT/third_party/miniaudio" || {
  echo "error: cannot build third_party/miniaudio (see $OUT/miniaudio.build.log)" >&2; exit 1; }
# Nuklear needs the SDL3 headers and links against SDL3.
if [ ! -f "$EXT/libnuklear.a" ] || [ "$ROOT/third_party/nuklear/nuklear_impl.c" -nt "$EXT/libnuklear.a" ]; then
  if "$CXX" -c "$ROOT/third_party/nuklear/nuklear_impl.c" -o "$EXT/nuklear.o" -O2 \
      -I"$ROOT/third_party/nuklear" $(pkg-config --cflags sdl3) >"$OUT/nuklear.build.log" 2>&1; then
    ar rcs "$EXT/libnuklear.a" "$EXT/nuklear.o"
    printf 'built external library: %s\n' "$EXT/libnuklear.a"
  else
    echo "error: cannot build third_party/nuklear (see $OUT/nuklear.build.log)" >&2; exit 1
  fi
fi

pkg_libs() {
  pkg-config --cflags --libs "$@" 2>/dev/null || true
}

# --- generated fixtures (never vendored, never committed) -------------------

CLIP="$OUT/clip.mp4"
if [ ! -f "$CLIP" ] && command -v ffmpeg >/dev/null 2>&1; then
  if ffmpeg -loglevel error -y -f lavfi \
      -i testsrc=size=64x48:rate=10:duration=1 -pix_fmt yuv420p \
      "$CLIP" >"$OUT/clip.build.log" 2>&1; then
    printf 'generated fixture: %s\n' "$CLIP"
  else
    rm -f "$CLIP"
  fi
fi

# Thread DataStack TLS definition for tests that include datastack.hp.
# Prefer the libc object when that target was built; otherwise compile the
# one-line TLS definition so a plain `c+` build does not fail to link.
if [ ! -f "$ROOT/build/libc/datastack_tls.o" ] && \
   [ ! -f "$ROOT/build/compat/cmake/CMakeFiles/cplus_hardened_libc.dir/src/stdlib/datastack_tls.c.o" ]; then
  if [ ! -f "$OUT/datastack_tls.o" ] || \
     [ "$ROOT/stdlib/cplus_stl/seq_runtime.cp" -nt "$OUT/datastack_tls.o" ]; then
    "$CPLUS" -c "$ROOT/stdlib/cplus_stl/seq_runtime.cp" -o "$OUT/datastack_tls.o" \
      >"$OUT/datastack_tls.build.log" 2>&1 || true
  fi
fi

# Libraries a test needs, decided by the C+ headers it includes.
libs_for() {
  _src="$1"
  _out=""
  if grep -qE 'stdlib/(json|serialization)\.hp' "$_src"; then
    _out="$_out -I$ROOT/third_party/yyjson -L$EXT -lyyjson"
  fi
  if grep -qE 'stdlib/(image|text)\.hp' "$_src"; then
    _out="$_out -I$ROOT/third_party/stb -L$EXT -lstb"
  fi
  if grep -q 'stdlib/audio.hp' "$_src"; then
    # -Wl, form: the driver's CLI would treat a bare "-framework X" operand as
    # an input file, so pass the pair through to the linker as one argument.
    _out="$_out -I$ROOT/third_party/miniaudio -L$EXT -lminiaudio \
      -Wl,-framework,CoreFoundation -Wl,-framework,CoreAudio \
      -Wl,-framework,AudioToolbox"
  fi
  if grep -qE 'stdlib/(window|graphics|input|gui)\.hp' "$_src"; then
    # SDL3 ships its headers under a system prefix; mark them -isystem so C+
    # diagnostics are not raised on third-party headers.
    _sdl=$(pkg_libs sdl3)
    _sdl=$(echo "$_sdl" | sed -E 's#(^| )-I#\1-isystem#g')
    _out="$_out $_sdl"
  fi
  if grep -q 'stdlib/gui.hp' "$_src"; then
    # nuklear_impl.c sets NK_NO_STB_TRUETYPE_IMPLEMENTATION; stb is the single
    # implementation of stb_truetype/stb_rect_pack in this build.
    _out="$_out -I$ROOT/third_party/nuklear -I$ROOT/third_party/stb -L$EXT -lnuklear -lstb"
  fi
  if grep -q 'stdlib/http.hp' "$_src"; then
    _out="$_out $(pkg_libs libcurl)"
  fi
  if grep -q 'stdlib/async.hp' "$_src"; then
    _out="$_out $(pkg_libs libuv)"
  fi
  if grep -q 'stdlib/video.hp' "$_src"; then
    _ff=$(pkg_libs libavformat libavcodec libavutil)
    # Mark ffmpeg headers as system headers so C+ diagnostics don't fire on
    # third-party headers.
    _ff=$(echo "$_ff" | sed -E 's#-I([^ ]*ffmpeg[^ ]*/include)#-isystem\1#g')
    _out="$_out $_ff"
  fi
  if grep -q 'stdlib/stl_adaptors.hp' "$_src"; then
    # The adaptor containers call the one-time C ABI shim; it provides its own
    # thread data stack, so datastack_tls.o must NOT also be linked.
    for _n in adaptor_shim adaptor_shim_ops; do
      _o="$EXT/$_n.o"
      if [ ! -f "$_o" ] || [ "$ROOT/examples/cplus_stl/$_n.cp" -nt "$_o" ]; then
        "$CPLUS" --legacy-c --sanitize=none -I"$ROOT" -I"$ROOT/third_party/ctl" \
          -I"$ROOT/examples/cplus_stl" -c "$ROOT/examples/cplus_stl/$_n.cp" \
          -o "$_o" >"$OUT/$_n.build.log" 2>&1 || { echo "error: $_n shim build failed" >&2; }
      fi
      [ -f "$_o" ] && _out="$_out $_o"
    done
  elif grep -qE 'stdlib/(datastack|scoped_mem|cplus_stack)\.hp' "$_src"; then
    if [ -f "$ROOT/build/libc/datastack_tls.o" ]; then
      _out="$_out $ROOT/build/libc/datastack_tls.o"
    elif [ -f "$ROOT/build/compat/cmake/CMakeFiles/cplus_hardened_libc.dir/src/stdlib/datastack_tls.c.o" ]; then
      _out="$_out $ROOT/build/compat/cmake/CMakeFiles/cplus_hardened_libc.dir/src/stdlib/datastack_tls.c.o"
    elif [ -f "$OUT/datastack_tls.o" ]; then
      _out="$_out $OUT/datastack_tls.o"
    fi
  fi
  echo "$_out"
}

# --- single-translation-unit tests -----------------------------------------

for src in "$ROOT"/tests/stdlib/*.cp; do
  [ -e "$src" ] || continue
  name=$(basename "$src"); name=${name%.cp}
  matches "$name" || continue
  case "$name" in bench_*|run_adversarial) continue ;; esac
  exe="$OUT/$name"

  # A test whose dependency is unavailable is skipped, never silently passed.
  case "$name" in
    video_test)
      [ -f "$CLIP" ] || { skip "$name" "ffmpeg CLI unavailable for the fixture"; continue; } ;;
    sdl_test|gui_test)
      pkg-config --exists sdl3 || { skip "$name" "SDL3 development files missing"; continue; } ;;
    http_test|http_issue63_test)
      pkg-config --exists libcurl || { skip "$name" "libcurl development files missing"; continue; } ;;
    async_test)
      pkg-config --exists libuv || { skip "$name" "libuv development files missing"; continue; } ;;
  esac

  libs=$(libs_for "$src")
  # dedupe libs
  _dedup=""; for _l in $libs; do case " $_dedup " in *" $_l "*) ;; *) _dedup="$_dedup $_l" ;; esac; done; libs="$_dedup" 
  # dedupe libs
  _dedup=""; for _l in $libs; do case " $_dedup " in *" $_l "*) ;; *) _dedup="$_dedup $_l" ;; esac; done; libs="$_dedup"
  # dedupe libs
  _dedup=""; for _l in $libs; do case " $_dedup " in *" $_l "*) ;; *) _dedup="$_dedup $_l" ;; esac; done; libs="$_dedup"
  extra=""
  case "$name" in
    sdl_test|gui_test|image_test|video_test|demo_sdl_demo|demo_gui_demo|demo_image_demo|demo_video_demo) extra="--default --no-werror" ;;
    strict_meta_query) extra="--strict --sanitize=none" ;;
    # These fixtures deliberately call drop() more than once to prove that a
    # second release is inert.  Keep the diagnostic visible in the log without
    # promoting it to a build failure for an intentional adversarial case.
    audio_heap_stability|deep_net|deep_net_task5|deep_file_lifecycle|collections_test|deep_collections_boundary|deep_collections_collisions|deep_collections_growth|containers_safety_test|adversarial|deep_log_task5|deep_string_append|deep_string_task4|deep_thread_task5|deep_vector_task4|log_test|concurrency_api_test) extra="--default --no-werror" ;;
  esac
  if ! "$CPLUS" $extra "$src" $libs -o "$exe" >"$OUT/$name.build.log" 2>&1; then
    fail "$name" "compilation failed; see build/stdlib-tests/$name.build.log"
    continue
  fi

  stdin_file="$ROOT/tests/stdlib/$name.stdin"
  if [ -f "$stdin_file" ]; then
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
      "$exe" <"$stdin_file" >"$OUT/$name.stdout" 2>"$OUT/$name.stderr"
  else
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
      "$exe" </dev/null >"$OUT/$name.stdout" 2>"$OUT/$name.stderr"
  fi
  rc=$?
  if [ "$rc" -ne 0 ]; then
    fail "$name" "exited with $rc; stderr: $(head -2 "$OUT/$name.stderr" | tr '\n' ' ')"
    continue
  fi
  if [ -f "$ROOT/tests/stdlib/$name.expected" ]; then
    if ! diff -u "$ROOT/tests/stdlib/$name.expected" "$OUT/$name.stdout" \
        >"$OUT/$name.diff" 2>&1; then
      fail "$name" "stdout mismatch; see build/stdlib-tests/$name.diff"
      continue
    fi
  fi
  pass "$name"
done

# --- examples (build and run; every demo must exit 0) ----------------------

EXOUT="$OUT/examples"
mkdir -p "$EXOUT"
for src in "$ROOT"/tests/stdlib/examples/*.cp; do
  [ -e "$src" ] || continue
  base=$(basename "$src"); base=${base%.cp}
  name="demo_$base"
  matches "$name" || continue
  case "$base" in
    video_demo)
      [ -f "$CLIP" ] || { skip "$name" "ffmpeg CLI unavailable for the fixture"; continue; } ;;
    sdl_demo|gui_demo)
      pkg-config --exists sdl3 || { skip "$name" "SDL3 development files missing"; continue; } ;;
    http_demo)
      pkg-config --exists libcurl || { skip "$name" "libcurl development files missing"; continue; } ;;
    async_demo)
      pkg-config --exists libuv || { skip "$name" "libuv development files missing"; continue; } ;;
  esac
  exe="$EXOUT/$base"
  libs=$(libs_for "$src")
  # dedupe libs
  _dedup=""; for _l in $libs; do case " $_dedup " in *" $_l "*) ;; *) _dedup="$_dedup $_l" ;; esac; done; libs="$_dedup"
  extra=""
  case "$name" in
    sdl_test|gui_test|image_test|video_test|demo_sdl_demo|demo_gui_demo|demo_image_demo|demo_video_demo) extra="--default --no-werror" ;;
    # These fixtures deliberately call drop() more than once to prove that a
    # second release is inert.  Keep the diagnostic visible in the log without
    # promoting it to a build failure for an intentional adversarial case.
    audio_heap_stability|deep_net|deep_net_task5|deep_file_lifecycle|collections_test|deep_collections_boundary|deep_collections_collisions|deep_collections_growth|containers_safety_test|adversarial|deep_log_task5|deep_string_append|deep_string_task4|deep_thread_task5|deep_vector_task4|log_test|concurrency_api_test) extra="--default --no-werror" ;;
  esac
  if ! "$CPLUS" $extra "$src" $libs -o "$exe" >"$OUT/$name.build.log" 2>&1; then
    fail "$name" "compilation failed; see build/stdlib-tests/$name.build.log"
    continue
  fi
  stdin_file="$ROOT/tests/stdlib/examples/$base.stdin"
  if [ -f "$stdin_file" ]; then
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
      "$exe" <"$stdin_file" >"$OUT/$name.stdout" 2>"$OUT/$name.stderr"
  else
    SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
      "$exe" </dev/null >"$OUT/$name.stdout" 2>"$OUT/$name.stderr"
  fi
  rc=$?
  if [ "$rc" -ne 0 ]; then
    fail "$name" "exited with $rc; stderr: $(head -2 "$OUT/$name.stderr" | tr '\n' ' ')"
    continue
  fi
  pass "$name"
done

# --- per-library API coverage (>= 80% each) --------------------------------

if matches "coverage"; then
  if sh "$ROOT/tests/stdlib/run_coverage.sh" >"$OUT/coverage.txt" 2>&1; then
    pass "coverage (API surface reachability; execution coverage: coverage_exec.sh)"
    sed 's/^/       /' "$OUT/coverage.txt"
  else
    fail "coverage" "below threshold; see build/stdlib-tests/coverage.txt"
    sed 's/^/       /' "$OUT/coverage.txt"
  fi
fi

# --- multi-TU tests (function-bearing and class-bearing .hp across TUs) ------

if matches "multi_tu"; then
  if "$CPLUS" "$ROOT/tests/stdlib/multi_tu/main.cp" \
      "$ROOT/tests/stdlib/multi_tu/part_a.cp" \
      "$ROOT/tests/stdlib/multi_tu/part_b.cp" \
      -o "$OUT/multi_tu" >"$OUT/multi_tu.build.log" 2>&1 && \
      printf '7\none\ntwo\nthree\n' | "$OUT/multi_tu" >"$OUT/multi_tu.out" 2>&1; then
    pass "multi_tu"
  else
    fail "multi_tu" "build or run failed; see build/stdlib-tests/multi_tu.build.log"
  fi
fi

if matches "multi_tu"; then
  if "$CPLUS" "$ROOT/tests/stdlib/multi_tu_meta/main.cp" \
      "$ROOT/tests/stdlib/multi_tu_meta/part_a.cp" \
      "$ROOT/tests/stdlib/multi_tu_meta/part_b.cp" \
      -o "$OUT/multi_tu_meta" >"$OUT/multi_tu_meta.build.log" 2>&1 && \
      "$OUT/multi_tu_meta" >"$OUT/multi_tu_meta.out" 2>"$OUT/multi_tu_meta.err" && \
      diff -u "$ROOT/tests/stdlib/multi_tu_meta.expected" \
        "$OUT/multi_tu_meta.out" >"$OUT/multi_tu_meta.diff" 2>&1 && \
      [ ! -s "$OUT/multi_tu_meta.err" ]; then
    pass "multi_tu_meta"
  else
    fail "multi_tu_meta" "build/run/output failed; see build/stdlib-tests/multi_tu_meta.build.log"
  fi
fi

if matches "class_linkage"; then
  if "$CPLUS" "$ROOT/tests/stdlib/known_gaps/class_linkage/main.cp" \
      "$ROOT/tests/stdlib/known_gaps/class_linkage/part_a.cp" \
      "$ROOT/tests/stdlib/known_gaps/class_linkage/part_b.cp" \
      -o "$OUT/class_linkage" >"$OUT/class_linkage.log" 2>&1 && \
      "$OUT/class_linkage" >"$OUT/class_linkage.out" 2>&1; then
    pass "class_linkage"
  else
    fail "class_linkage" "build or run failed; see build/stdlib-tests/class_linkage.log"
  fi
fi

# --- internal-scope visibility helpers -------------------------------------

if CPLUS_BIN="$CPLUS" sh "$ROOT/tests/stdlib/run_internal_visibility_tests.sh" \
    >"$OUT/internal_visibility.log" 2>&1; then
  pass "internal_visibility"
else
  fail "internal_visibility" "see build/stdlib-tests/internal_visibility.log"
fi

echo
echo "C+ stdlib tests: $PASS passed, $FAIL failed, $SKIPPED skipped"
if [ "$FAIL" -ne 0 ]; then
  printf '%s\n' "$FAILED"
  exit 1
fi
exit 0
