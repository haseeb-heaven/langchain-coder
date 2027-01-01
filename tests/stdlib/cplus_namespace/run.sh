#!/bin/sh
# Regression for issue #1010: the shipped stdlib facades must be includable
# through the public `<cplus/...>` namespace from a directory that is not the
# repository root and without an explicit -I for the stdlib or its vendored
# third-party headers.
# Prints: CPLUS_NAMESPACE_TEST <cases> <pass> <fail>.
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
CPLUS=${CPLUS_BIN:-"$ROOT/build/c+"}
. "$ROOT/examples/bounded.sh"
if [ ! -x "$CPLUS" ]; then
    echo "CPLUS_NAMESPACE_TEST 0 0 1"
    echo "cplus_namespace: compiler not found: $CPLUS" >&2
    exit 1
fi
WORK=${TMPDIR:-/tmp}/cplus_namespace_$$
mkdir -p "$WORK" || exit 2
trap 'rm -rf "$WORK"' EXIT HUP INT TERM
cd "$WORK" || exit 2

pkg_cflags() {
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
check() { # name header [extra args...]
    name=$1
    hdr=$2
    shift 2
    cases=$((cases + 1))
    src="$WORK/$name.cp"
    log="$WORK/$name.log"
    printf '#include <cplus/%s>\nint main(void) { return 0; }\n' "$hdr" >"$src"
    if bounded 120 "$CPLUS" -fsyntax-only --no-werror "$@" "$src" \
          >"$log" 2>&1; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "FAIL  <cplus/$hdr>" >&2
        tail -4 "$log" >&2
    fi
}
skip() { echo "skip  <cplus/$1> ($2)" >&2; }

# Pure C+ / vendored headers need no caller flags at all.
check net net.hp
check log log.hp
check gfx_microui gfx_microui.hp
check gfx_nuklear gfx_nuklear.hp
check json json.hp
check image image.hp
check text text.hp
check audio audio.hp
check cli cli.hp

# Headers that wrap a system SDK; the caller still links the library itself.
if SDL_CFLAGS=$(pkg_cflags sdl3); then
    check gfx_sdl3 gfx_sdl3.hp $SDL_CFLAGS
    check graphics graphics.hp $SDL_CFLAGS
    check window window.hp $SDL_CFLAGS
    check input input.hp $SDL_CFLAGS
    check gui gui.hp $SDL_CFLAGS
else
    skip gfx_sdl3 "pkg-config sdl3 unavailable"
fi
if CURL_CFLAGS=$(pkg_cflags libcurl); then
    check http http.hp $CURL_CFLAGS
else
    skip http "pkg-config libcurl unavailable"
fi
if UV_CFLAGS=$(pkg_cflags libuv); then
    check async async.hp $UV_CFLAGS
else
    skip async "pkg-config libuv unavailable"
fi

# An unknown stdlib header must fail with the normal "cannot find" error
# instead of falling through to the C backend's file-not-found noise.
cases=$((cases + 1))
printf '#include <cplus/does_not_exist.hp>\nint main(void) { return 0; }\n' \
    >"$WORK/missing.cp"
if bounded 120 "$CPLUS" -fsyntax-only "$WORK/missing.cp" \
      >"$WORK/missing.log" 2>&1; then
    fail=$((fail + 1))
    echo "FAIL  missing header was accepted" >&2
else
    if grep -q "cannot find C+ header" "$WORK/missing.log"; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        echo "FAIL  missing header diagnostic" >&2
        tail -4 "$WORK/missing.log" >&2
    fi
fi

echo "CPLUS_NAMESPACE_TEST $cases $pass $fail"
[ "$fail" -eq 0 ]
