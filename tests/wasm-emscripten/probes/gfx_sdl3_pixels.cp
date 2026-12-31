/* gfx_sdl3.hp: draw into the browser canvas and read the pixels back.
 * Runs in a real browser (tests/wasm-emscripten/browser-render.sh); the
 * expected result is the title "RENDER inside=200,60,30 bg=16,24,32". */
#include <stdio.h>
#include <emscripten.h>
#include "cplus/cplus.h"
#include "cplus/gfx_sdl3.hp"

int main(void) {
    cplus_gfx_window g;
    SDL_Surface *shot;
    g.window = (SDL_Window *)0;
    g.renderer = (SDL_Renderer *)0;
    if (!cplus_gfx_open(&g, "C+ gfx_sdl3", 320, 200)) {
        printf("gfx_pixels open=0\n");
        return 0;
    }
    cplus_gfx_clear(&g, 16, 24, 32);
    cplus_gfx_rect(&g, 20, 20, 120, 80, 200, 60, 30);
    cplus_gfx_present(&g);
    shot = SDL_RenderReadPixels(g.renderer, (const SDL_Rect *)0);
    if (shot == (SDL_Surface *)0) {
        printf("gfx_pixels read=0\n");
        cplus_gfx_close(&g);
        return 0;
    }
    {
        unsigned char *p = (unsigned char *)shot->pixels;
        int pitch = shot->pitch;
        int bpp = SDL_BITSPERPIXEL(shot->format);
        printf("gfx_pixels read=1 %dx%d bpp=%d\n", shot->w, shot->h, bpp);
        if (pitch > 0 && bpp >= 24) {
            size_t off_in = (size_t)40 * (size_t)pitch + (size_t)40 * (size_t)(bpp / 8);
            size_t off_bg = (size_t)5 * (size_t)pitch + (size_t)5 * (size_t)(bpp / 8);
            printf("gfx_pixels inside=%d,%d,%d bg=%d,%d,%d\n",
                   p[off_in + 0], p[off_in + 1], p[off_in + 2],
                   p[off_bg + 0], p[off_bg + 1], p[off_bg + 2]);
            {
                char title[128];
                snprintf(title, sizeof(title),
                         "RENDER inside=%d,%d,%d bg=%d,%d,%d",
                         p[off_in + 0], p[off_in + 1], p[off_in + 2],
                         p[off_bg + 0], p[off_bg + 1], p[off_bg + 2]);
                EM_ASM({ document.title = UTF8ToString($0); }, title);
            }
        }
    }
    SDL_DestroySurface(shot);
    cplus_gfx_close(&g);
    return 0;
}
