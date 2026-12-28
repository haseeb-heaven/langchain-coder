/* Backwards compatibility: the old two-line include form keeps compiling. */
#include <SDL3/SDL.h>
#include "stdlib/gfx_sdl3.hp"
#include <stdio.h>

int main(void) {
    cplus_gfx_window g;

    g.window = (SDL_Window *)0;
    g.renderer = (SDL_Renderer *)0;
    if (!cplus_gfx_open(&g, "legacy", 64, 48))
        return 2;
    cplus_gfx_clear(&g, 1, 2, 3);
    cplus_gfx_present(&g);
    cplus_gfx_close(&g);
    printf("GFX_LEGACY_INCLUDE ok\n");
    return 0;
}
