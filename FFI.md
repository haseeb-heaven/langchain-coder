# FFI in C+ — binding C libraries without losing the safety story

C+ does not have a separate "foreign function interface" runtime. A C library
is bound exactly the way a C program binds it: include its header, link its
library, and call it. What C+ adds is a *wrapper layer* (`stdlib/*.hp`) that
owns the library's handles with RAII and turns error codes into `error`
objects, so application code never juggles raw pointers by hand.

This document describes that contract, the diagnostics you will see, and the
licensing/build rules the repository follows.

## 1. The layering rule

```
application (.cp)  ->  C+ wrapper (.hp)  ->  upstream header (.h)  ->  upstream .c
```

- **Never paste upstream implementation into a `.hp` header.** One translation
  unit per library is compiled once with the C compiler, exactly as upstream
  documents. The repository does this in `third_party/stb/stb_impl.c`,
  `third_party/miniaudio/miniaudio.c` and `third_party/nuklear/nuklear_impl.c`.
- **The wrapper owns the handle.** Constructors acquire, `drop()` releases, and
  `valid()` answers "did construction succeed?". Examples:
  `stdlib/image.hp` (`image`), `stdlib/text.hp` (`font`),
  `stdlib/audio.hp` (`audio_context`, `audio_engine`, `audio_sound`,
  `audio_decoder`), `stdlib/video.hp` (`media`, `decoder`, `frame`).
- **Borrowed vs owned is explicit.** `image::pixel()` returns a borrowed
  pointer valid only while the image lives; `image_from_pixels()` returns an
  owned copy. `font::render()` fills a caller buffer and keeps no pointer.
- **No C ABI changes.** Wrappers are C++-style classes in headers; the C
  structs and the `sizeof`/`alignof` of upstream types are untouched. The C
  ABI is sacred (see `AGENTS.md`).

## 2. The `[CPLUS-FFI]` diagnostic

The C+ analyser proves bounds for memory it can see. A pointer that arrives
from a C API has an extent it cannot see, so it reports:

```
warning: [CPLUS-FFI] pointer parameter 'items' has unverifiable extent;
         subscript cannot be proven safe
```

This is a *disclosure*, not a bug. The examples that deliberately exercise a
C API are built with `--no-werror` so the disclosure does not fail the build,
and the warning stays visible in the log. Do **not** silence it globally:

- `--no-werror` is per-invocation and keeps the warning in the output.
- `#pragma GCC diagnostic ignored` and `-w` are forbidden by `AGENTS.md`;
  they hide the evidence instead of resolving it.
- The correct fix is to pass an extent the analyser can see
  (`count`, `capacity`, `size`) or to copy into a C+ array first.

`[CPLUS-ARITH] division by zero cannot be excluded` follows the same rule:
when a divisor comes from an API or user input, check it explicitly
(`hz == 0u ? 440u : hz`) instead of assuming.

## 3. Media bindings shipped today

| Media | C+ wrapper | Upstream | Vendored at | License |
| --- | --- | --- | --- | --- |
| Images (PNG/JPEG/BMP/TGA) | `stdlib/image.hp` | stb_image, stb_image_write | `third_party/stb/` | public domain / MIT |
| Text / fonts | `stdlib/text.hp` | stb_truetype, stb_rect_pack | `third_party/stb/` | public domain / MIT |
| Audio decode + playback | `stdlib/audio.hp` | miniaudio (WAV/MP3/FLAC/Vorbis) | `third_party/miniaudio/` | public domain / MIT-0 |
| Video demux/decode | `stdlib/video.hp` | FFmpeg (libavformat/libavcodec/libavutil) | system (`pkg-config`) | LGPL 2.1+ (GPL if built with `--enable-gpl`) |
| 2D window/raster | `stdlib/gfx_sdl3.hp`, `stdlib/graphics.hp`, `stdlib/window.hp` | SDL3 | system (`pkg-config sdl3`) | zlib |
| GUI | `stdlib/gui.hp`, `stdlib/gfx_microui.hp` | Nuklear, microui | `third_party/nuklear/`, `stdlib/microui/` | MIT / public domain |
| 3D | `stdlib/math3d.hp`, `stdlib/mesh3d.hp`, `stdlib/scene3d.hp`, raylib | first-party + raylib | first-party / system | MIT (first-party), zlib (raylib) |

Every wrapper keeps the upstream licence and attribution. See
the showcase repository's per-project `THIRD_PARTY.md` files (the media examples moved to `haseeb-heaven/awesome-c-plus`).

Every C+ stdlib facade is also reachable through the shared `<cplus/...>`
namespace: `#include <cplus/gfx_sdl3.hp>` resolves exactly like
`#include "stdlib/gfx_sdl3.hp"`. The vendored headers (`third_party/yyjson`,
`third_party/nuklear`, `third_party/stb`, `third_party/miniaudio`) ship with
the SDK and are on the default search path. Headers that wrap a system SDK
(SDL3, libcurl, libuv, FFmpeg) still need that development package installed;
their standard Homebrew prefixes (`/opt/homebrew/include`, `/usr/local/include`)
are searched automatically when present, and linking still uses the
`pkg-config` flags for the library (for example `pkg-config --libs sdl3`).

## 4. Build recipes

**stb (image + text)** — one object, no extra link flags:

```sh
clang -c third_party/stb/stb_impl.c -o out/stb_impl.o -O2 -Ithird_party/stb
c+ app.cp --default -I. -Ithird_party/stb -o out/app \
    -- out/stb_impl.o
```

**miniaudio (audio)**:

```sh
clang -c third_party/miniaudio/miniaudio.c -o out/miniaudio.o -O2 \
    -Ithird_party/miniaudio
c+ app.cp --default -I. -Ithird_party/miniaudio -o out/app \
    -- out/miniaudio.o -framework CoreAudio -framework AudioToolbox \
    -framework CoreFoundation
```

**FFmpeg (video)** — `pkg-config` supplies both include and link flags:

```sh
c+ app.cp --default -I. \
    $(pkg-config --cflags libavformat libavcodec libavutil) -o out/app \
    -- $(pkg-config --libs libavformat libavcodec libavutil)
```

FFmpeg 9 headers contain union type-punning helpers (`libavutil/intfloat.h`)
that the C+ lifetime checker reports as false positives. the showcase's `apps-desktop/media-proofs/build.sh`
therefore retries the video proof in `--legacy-c` mode and prints a `note`.
This is a header-compatibility fallback, not a licence or safety bypass; the
rest of the suite is built in `--default` mode.

## 5. Worked examples

- `apps-desktop/media-proofs` `image_proof.cp` — build pixels, write PNG, decode it
  back, compare all 64×64 pixels, print `IMAGE_PROOF ... mismatches=0`.
- `apps-desktop/media-proofs` `text_proof.cp` — load a system TrueType font, measure a
  string, rasterise it, count ink pixels, write `text_proof.png`.
- `apps-desktop/media-proofs` `audio_proof.cp` — synthesise a 440 Hz WAV, decode it
  with miniaudio, measure the peak, play it on the null backend.
- `apps-desktop/media-proofs` `video_proof.cp` — generate a 1 s clip with the ffmpeg
  CLI, demux/decode every frame, report streams, size, duration and count.

Run all of them with:

```sh
# run inside haseeb-heaven/awesome-c-plus/apps-desktop/media-proofs/
./build.sh
python3 -m unittest tests/media-proofs/test_media_proofs.py -v
```

## 6. Checklist for a new binding

1. Vendor upstream under `third_party/<name>/` with its `LICENSE`, or document
   the system package and its licence.
2. Add one `<name>_impl.c` translation unit; never `#define` implementation
   macros in a `.hp`.
3. Write a `stdlib/<name>.hp` wrapper: constructor, `valid()`, `drop()`, and
   error mapping through `stdlib/error.hp`.
4. Add a proof example that exercises the real code path and prints a
   machine-readable line.
5. Record the licence in the project's `THIRD_PARTY.md` and the build flags in
   the showcase's `apps-desktop/media-proofs/build.sh`.
