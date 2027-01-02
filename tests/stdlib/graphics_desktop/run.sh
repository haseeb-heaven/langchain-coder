#!/bin/sh
# Desktop correctness gate for the C+ graphics/GUI stdlib headers.
#
# Every header is compiled from `<cplus/...>` and every runnable smoke test is
# built and executed natively with SDL3 on the dummy video/audio drivers, so a
# header that stops compiling, linking or running fails this suite.
#
# Prints: GRAPHICS_DESKTOP <cases> <pass> <fail> <skip>
set -u
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../../.." && pwd)
cd "$ROOT" || exit 2
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
. "$ROOT/examples/bounded.sh"
if [ ! -x "$CPLUS" ]; then
    echo "GRAPHICS_DESKTOP 0 0 1 0"
    echo "graphics_desktop: compiler not found: $CPLUS" >&2
    exit 1
fi

EXT="$ROOT/build/ext"
OUT="$ROOT/tests/out/graphics_desktop"
mkdir -p "$EXT" "$OUT" || exit 2

CC=${CPLUS_CLANG:-clang}
AR=${CPLUS_AR:-ar}

have_sdl=0
if command -v pkg-config >/dev/null 2>&1 && pkg-config --exists sdl3 2>/dev/null; then
    have_sdl=1
fi
SDL_FLAGS=""
if [ "$have_sdl" = "1" ]; then
    SDL_FLAGS=$(pkg-config --cflags --libs sdl3 2>/dev/null | sed -E 's#(^| )-I#\1-isystem#g')
fi

cases=0
pass=0
fail=0
skip=0

ok()   { cases=$((cases + 1)); pass=$((pass + 1)); echo "PASS  $1"; }
bad()  { cases=$((cases + 1)); fail=$((fail + 1)); echo "FAIL  $1${2:+  ($2)}"; }
skipped() { cases=$((cases + 1)); skip=$((skip + 1)); echo "SKIP  $1${2:+  ($2)}"; }

# --- external translation units (compiled once each) ------------------------

build_lib() { # name source include-dirs...
    name=$1; src=$2; shift 2
    lib="$EXT/lib$name.a"
    if [ -f "$lib" ] && [ ! "$src" -nt "$lib" ]; then
        return 0
    fi
    if ! $CC -c "$src" -o "$EXT/$name.o" -O2 "$@" >"$OUT/$name.build.log" 2>&1; then
        return 1
    fi
    $AR rcs "$lib" "$EXT/$name.o" || return 1
    return 0
}

build_obj() { # name source include-dirs...
    name=$1; src=$2; shift 2
    obj="$EXT/$name.o"
    if [ -f "$obj" ] && [ ! "$src" -nt "$obj" ]; then
        return 0
    fi
    $CC -c "$src" -o "$obj" -O2 "$@" >"$OUT/$name.build.log" 2>&1
}

# --- 1. every graphics header compiles self-contained from <cplus/...> -------

header_check() { # name extra-flags...
    name=$1; shift
    src="$OUT/hdr_$name.cp"
    printf '#include <cplus/%s.hp>\nint main(void) { return 0; }\n' "$name" >"$src"
    if bounded 180 "$CPLUS" -fsyntax-only --no-werror $SDL_FLAGS "$@" "$src" \
          >"$OUT/hdr_$name.log" 2>&1; then
        ok "header $name"
    else
        bad "header $name" "see tests/out/graphics_desktop/hdr_$name.log"
        tail -4 "$OUT/hdr_$name.log" | sed 's/^/      /'
    fi
}

header_check gameeng
header_check scene3d
header_check advanced_color
header_check gfx_nuklear
header_check gfx_microui
if [ "$have_sdl" = "1" ]; then
    header_check gfx_sdl3
    header_check window
    header_check graphics
    header_check gui
    header_check input
fi

# --- 2. pure (window-free) runtime smoke ------------------------------------

if bounded 180 "$CPLUS" "$HERE/headers_smoke.cp" -I. --no-werror \
      -o "$OUT/headers_smoke" >"$OUT/headers_smoke.build.log" 2>&1 &&
   bounded 30 "$OUT/headers_smoke" >"$OUT/headers_smoke.out" 2>&1 &&
   grep -qF 'GRAPHICS_PURE 0' "$OUT/headers_smoke.out"; then
    ok "headers_smoke (gameeng/scene3d/color)"
else
    bad "headers_smoke (gameeng/scene3d/color)" "see tests/out/graphics_desktop/headers_smoke.*"
    tail -6 "$OUT/headers_smoke.build.log" 2>/dev/null | sed 's/^/      /'
    cat "$OUT/headers_smoke.out" 2>/dev/null | tail -4 | sed 's/^/      /'
fi

if [ "$have_sdl" != "1" ]; then
    echo "graphics_desktop: pkg-config sdl3 unavailable; skipping SDL3 cases" >&2
    skipped "sdl3 headers/runtime" "SDL3 development files missing"
    echo "GRAPHICS_DESKTOP $cases $pass $fail $skip"
    [ "$fail" -eq 0 ]
    exit $?
fi

# --- 3. vendor libraries the SDL3 graphics headers link against -------------

build_lib stb "$ROOT/third_party/stb/stb_impl.c" -I"$ROOT/third_party/stb" || {
    bad "build libstb"; echo "GRAPHICS_DESKTOP $cases $pass $fail $skip"; exit 1; }
build_lib nuklear "$ROOT/third_party/nuklear/nuklear_impl.c" \
    -I"$ROOT/third_party/nuklear" $(pkg-config --cflags sdl3) || {
    bad "build libnuklear"; echo "GRAPHICS_DESKTOP $cases $pass $fail $skip"; exit 1; }
build_obj nuklear_gui_backend "$ROOT/stdlib/nuklear/nuklear_gui_backend.c" \
    -I"$ROOT/third_party/nuklear" -I"$ROOT/third_party/stb" \
    $(pkg-config --cflags sdl3) || {
    bad "build nuklear_gui_backend"; echo "GRAPHICS_DESKTOP $cases $pass $fail $skip"; exit 1; }

run_compile() { # name source extra-cflags extra-link...
    name=$1; src=$2; cflags=$3; shift 3
    if ! bounded 180 "$CPLUS" "$src" -I. --no-werror $SDL_FLAGS $cflags \
          -o "$OUT/$name" -- "$@" >"$OUT/$name.build.log" 2>&1; then
        return 1
    fi
    return 0
}

run_demo() { # name source marker extra-cflags extra-link...
    name=$1; src=$2; marker=$3; cflags=$4; shift 4
    if ! run_compile "$name" "$src" "$cflags" "$@"; then
        bad "$name" "build failed; see tests/out/graphics_desktop/$name.build.log"
        tail -4 "$OUT/$name.build.log" | sed 's/^/      /'
        return
    fi
    if bounded 30 env SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy "$OUT/$name" \
          >"$OUT/$name.out" 2>&1 && grep -qF "$marker" "$OUT/$name.out"; then
        ok "$name"
    else
        bad "$name" "run failed; see tests/out/graphics_desktop/$name.out"
        tail -4 "$OUT/$name.out" | sed 's/^/      /'
    fi
}

# --- 4. SDL3 window / graphics / input / gui --------------------------------

run_demo sdl_demo "$ROOT/tests/stdlib/examples/sdl_demo.cp" 'shot 128 96' ""

run_demo gui_demo "$ROOT/tests/stdlib/examples/gui_demo.cp" 'gui 1' \
    "-I$ROOT/third_party/nuklear -I$ROOT/third_party/stb" \
    "$EXT/libnuklear.a" "$EXT/libstb.a"

# --- 5. gfx_nuklear.hp and gfx_microui.hp -----------------------------------

nk_shot="$OUT/nuklear_shot.bmp"
rm -f "$nk_shot"
if run_compile nuklear_smoke "$HERE/nuklear_smoke.cp" \
      "-I$ROOT/third_party/nuklear" \
      "$EXT/nuklear_gui_backend.o" "$EXT/libnuklear.a" "$EXT/libstb.a" &&
   bounded 30 env SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
      "$OUT/nuklear_smoke" "$nk_shot" >"$OUT/nuklear_smoke.out" 2>&1 &&
   grep -qF 'NKGUI 0' "$OUT/nuklear_smoke.out" && [ -s "$nk_shot" ]; then
    ok "gfx_nuklear smoke"
else
    bad "gfx_nuklear smoke" "see tests/out/graphics_desktop/nuklear_smoke.*"
    tail -4 "$OUT/nuklear_smoke.build.log" 2>/dev/null | sed 's/^/      /'
    tail -4 "$OUT/nuklear_smoke.out" 2>/dev/null | sed 's/^/      /'
fi

# Regression #1098: synthetic SDL input must reach the Nuklear widgets.
if run_compile nuklear_input "$HERE/nuklear_input.cp" \
      "-I$ROOT/third_party/nuklear" \
      "$EXT/nuklear_gui_backend.o" "$EXT/libnuklear.a" "$EXT/libstb.a" &&
   bounded 30 env SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
      "$OUT/nuklear_input" >"$OUT/nuklear_input.out" 2>&1 &&
   grep -qF 'nuklear_input clicks 0 -> 1 (next 1,' "$OUT/nuklear_input.out"; then
    ok "gfx_nuklear input"
else
    bad "gfx_nuklear input" "see tests/out/graphics_desktop/nuklear_input.*"
    tail -4 "$OUT/nuklear_input.build.log" 2>/dev/null | sed 's/^/      /'
    tail -4 "$OUT/nuklear_input.out" 2>/dev/null | sed 's/^/      /'
fi

build_obj microui "$ROOT/stdlib/microui/microui.c" -I"$ROOT/stdlib/microui" || true
build_obj microui_sdl3_backend "$ROOT/stdlib/microui/microui_sdl3_backend.c" \
    -I"$ROOT/stdlib/microui" $(pkg-config --cflags sdl3) || true
mu_shot="$OUT/microui_shot.bmp"
rm -f "$mu_shot"
if [ -f "$EXT/microui.o" ] && [ -f "$EXT/microui_sdl3_backend.o" ] &&
   run_compile microui_smoke "$HERE/microui_smoke.cp" \
      "-I$ROOT/stdlib/microui" \
      "$EXT/microui_sdl3_backend.o" "$EXT/microui.o" &&
   bounded 30 env SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
      "$OUT/microui_smoke" "$mu_shot" >"$OUT/microui_smoke.out" 2>&1 &&
   grep -qF 'MUGUI 0' "$OUT/microui_smoke.out" && [ -s "$mu_shot" ]; then
    ok "gfx_microui smoke"
else
    bad "gfx_microui smoke" "see tests/out/graphics_desktop/microui_smoke.*"
    tail -4 "$OUT/microui.build.log" 2>/dev/null | sed 's/^/      /'
    tail -4 "$OUT/microui_smoke.build.log" 2>/dev/null | sed 's/^/      /'
    tail -4 "$OUT/microui_smoke.out" 2>/dev/null | sed 's/^/      /'
fi

# --- 6. image.hp ------------------------------------------------------------

run_demo image_demo "$ROOT/tests/stdlib/examples/image_demo.cp" 'loaded 8 8 210 210 200' \
    "-I$ROOT/third_party/stb" "$EXT/libstb.a"

# --- 7. audio.hp ------------------------------------------------------------

if build_lib miniaudio "$ROOT/third_party/miniaudio/miniaudio_impl.c" \
      -I"$ROOT/third_party/miniaudio"; then
    run_demo audio_demo "$ROOT/tests/stdlib/examples/audio_demo.cp" 'decoder 1' \
        "-I$ROOT/third_party/miniaudio" "$EXT/libminiaudio.a" \
        -Wl,-framework,CoreFoundation -Wl,-framework,CoreAudio \
        -Wl,-framework,AudioToolbox
else
    skipped "audio_demo" "miniaudio failed to build; see tests/out/graphics_desktop/miniaudio.build.log"
fi

echo "GRAPHICS_DESKTOP $cases $pass $fail $skip"
[ "$fail" -eq 0 ]
