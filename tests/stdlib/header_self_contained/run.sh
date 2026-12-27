#!/bin/sh
# Self-containment gate for the C+ stdlib headers that wrap third-party C
# libraries.  Each header must compile from a source that includes only the C+
# header itself: no extra manual includes and no extra stdlib subdirectory -I.
# Prints: HEADER_SELF_CONTAINED <cases> <pass> <fail>.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
cd "$ROOT" || exit 2
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
. "$ROOT/examples/bounded.sh"
if [ ! -x "$CPLUS" ]; then
    echo "HEADER_SELF_CONTAINED 0 0 1"
    echo "header_self_contained: compiler not found: $CPLUS" >&2
    exit 1
fi
WORK=${TMPDIR:-/tmp}/cplus_hdr_self_$$
mkdir -p "$WORK" || exit 2
trap 'rm -rf "$WORK"' EXIT HUP INT TERM

pkg_cflags() { # package...
    if ! command -v pkg-config >/dev/null 2>&1; then
        return 1
    fi
    for p in "$@"; do
        pkg-config --exists "$p" 2>/dev/null || return 1
    done
    pkg-config --cflags "$@" 2>/dev/null | sed -E 's#(^| )-I#\1-isystem#g'
}

cases=0
pass=0
fail=0
check() { # name header [extra compiler args...]
    name=$1
    hdr=$2
    shift 2
    if [ "${SKIP_DEP:-0}" = "1" ]; then
        return 0
    fi
    cases=$((cases + 1))
    src="$WORK/$name.cp"
    log="$WORK/$name.log"
    printf '#include "stdlib/%s"\nint main(void) { return 0; }\n' "$hdr" >"$src"
    if bounded 120 "$CPLUS" -fsyntax-only --no-werror -I. "$@" "$src" \
          >"$log" 2>&1; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "FAIL  $hdr" >&2
        tail -4 "$log" >&2
    fi
}

# Pure C+ wrappers with no third-party dependency.
check net net.hp
check log log.hp
check gfx_microui gfx_microui.hp
check gfx_nuklear gfx_nuklear.hp

# SDL3 wrappers.
SDL_CFLAGS=$(pkg_cflags sdl3) || SDL_CFLAGS=""
if [ -n "$SDL_CFLAGS" ] || pkg-config --exists sdl3 2>/dev/null; then
    check gfx_sdl3 gfx_sdl3.hp $SDL_CFLAGS
    check graphics graphics.hp $SDL_CFLAGS
    check window window.hp $SDL_CFLAGS
    check input input.hp $SDL_CFLAGS
    if [ -d third_party/nuklear ]; then
        check gui gui.hp $SDL_CFLAGS -isystemthird_party/nuklear
    fi
else
    echo "header_self_contained: skipping SDL3 headers (pkg-config sdl3 unavailable)" >&2
fi

# Vendored header wrappers.
if [ -d third_party/stb ]; then
    check image image.hp -isystemthird_party/stb
    check text text.hp -isystemthird_party/stb
fi
if [ -d third_party/yyjson ]; then
    check json json.hp -isystemthird_party/yyjson
fi
if [ -d third_party/miniaudio ]; then
    check audio audio.hp -isystemthird_party/miniaudio
fi
if [ -d third_party/nuklear ]; then
    check nuklear_adapt nuklear_adapt.hp -isystemthird_party/nuklear
fi

# System library wrappers.
CURL_CFLAGS=$(pkg_cflags libcurl) || CURL_CFLAGS=""
if command -v pkg-config >/dev/null 2>&1 && pkg-config --exists libcurl 2>/dev/null; then
    check http http.hp $CURL_CFLAGS
fi
UV_CFLAGS=$(pkg_cflags libuv) || UV_CFLAGS=""
if command -v pkg-config >/dev/null 2>&1 && pkg-config --exists libuv 2>/dev/null; then
    check async async.hp $UV_CFLAGS
fi
FF_CFLAGS=$(pkg_cflags libavformat libavcodec libavutil) || FF_CFLAGS=""
if command -v pkg-config >/dev/null 2>&1 &&
   pkg-config --exists libavformat libavcodec libavutil 2>/dev/null; then
    check video video.hp $FF_CFLAGS
fi

echo "HEADER_SELF_CONTAINED $cases $pass $fail"
[ "$fail" -eq 0 ]
