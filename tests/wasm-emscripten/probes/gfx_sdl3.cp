/* gfx_sdl3.hp: self-contained SDL3 facade draws into the page canvas. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "cplus/gfx_sdl3.hp"

int main(void) {
    cplus_gfx_window g;
    g.window = (SDL_Window *)0;
    g.renderer = (SDL_Renderer *)0;
    if (!cplus_gfx_open(&g, "C+ gfx_sdl3", 320, 200)) {
        printf("gfx_sdl3 open=0\n");
        return 0;
    }
    cplus_gfx_clear(&g, 16, 24, 32);
    cplus_gfx_rect(&g, 20, 20, 120, 80, 200, 60, 30);
    cplus_gfx_text(&g, 24, 24, "C+ WebAssembly");
    cplus_gfx_present(&g);
    printf("gfx_sdl3 open=1\n");
    cplus_gfx_close(&g);
    return 0;
}
