#!/bin/sh
# Issue #79: deterministic SDL3 lifecycle proof using a recording stub.
# Prints: GFX_SDL3_TEST <cases> <pass> <fail>.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
cd "$ROOT" || exit 2
export PATH=/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin
D=tests/stdlib/gfx_sdl3
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
. "$ROOT/examples/bounded.sh"
if [ ! -x "$CPLUS" ]; then
    echo "GFX_SDL3_TEST FAIL compiler"; exit 1
fi
WORK=${TMPDIR:-/tmp}/cplus_gfx_sdl3_$$
mkdir -p "$WORK" || exit 2
trap 'rm -rf "$WORK"' EXIT HUP INT TERM
# The test deliberately passes NULL handles/items to prove the guards fail
# closed; those arguments trigger C+ lifetime warnings, so do not promote
# warnings to errors for this adversarial fixture.
if ! bounded 300 "$CPLUS" "$D/test.cp" --no-werror -I. -I"$D/stub" -o "$WORK/test" \
      >"$WORK/build.log" 2>&1; then
    echo "GFX_SDL3_TEST FAIL build"; tail -6 "$WORK/build.log"; exit 1
fi
bounded 30 "$WORK/test" >"$WORK/out" 2>"$WORK/err" || { echo "GFX_SDL3_TEST FAIL run"; cat "$WORK/out"; exit 1; }
if ! grep -qF 'GFX_SDL3 0' "$WORK/out"; then
    echo "GFX_SDL3_TEST 1 0 1"; cat "$WORK/out"; exit 1
fi

# Self-containment: including only stdlib/gfx_sdl3.hp must bring in SDL3 and
# compile/run a real window program. The old two-line form must keep working.
if command -v pkg-config >/dev/null 2>&1 && pkg-config --exists sdl3 2>/dev/null; then
    SDL_CFLAGS=$(pkg-config --cflags sdl3 | sed -E 's#(^| )-I#\1-isystem#g')
    SDL_LIBS=$(pkg-config --libs sdl3)
    if ! bounded 300 "$CPLUS" "$D/self_contained.cp" --no-werror -I. \
          $SDL_CFLAGS $SDL_LIBS -o "$WORK/self_contained" \
          >"$WORK/self_build.log" 2>&1; then
        echo "GFX_SDL3_TEST FAIL self-contained-build"
        tail -6 "$WORK/self_build.log"; exit 1
    fi
    if ! SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
          bounded 30 "$WORK/self_contained" "$WORK/self.bmp" \
          >"$WORK/self_out" 2>"$WORK/self_err" ||
       ! grep -qF 'GFX_SELF_CONTAINED saved=1' "$WORK/self_out" ||
       [ ! -s "$WORK/self.bmp" ]; then
        echo "GFX_SDL3_TEST FAIL self-contained-run"
        cat "$WORK/self_out"; cat "$WORK/self_err"; exit 1
    fi
    if ! bounded 300 "$CPLUS" "$D/legacy_two_line.cp" --no-werror -I. \
          $SDL_CFLAGS $SDL_LIBS -o "$WORK/legacy" \
          >"$WORK/legacy_build.log" 2>&1; then
        echo "GFX_SDL3_TEST FAIL legacy-build"
        tail -6 "$WORK/legacy_build.log"; exit 1
    fi
    if ! SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
          bounded 30 "$WORK/legacy" >"$WORK/legacy_out" 2>"$WORK/legacy_err" ||
       ! grep -qF 'GFX_LEGACY_INCLUDE ok' "$WORK/legacy_out"; then
        echo "GFX_SDL3_TEST FAIL legacy-run"
        cat "$WORK/legacy_out"; cat "$WORK/legacy_err"; exit 1
    fi
else
    echo "gfx_sdl3: skipping real SDL3 self-containment test (pkg-config sdl3 unavailable)" >&2
fi

echo "GFX_SDL3_TEST 1 1 0"
