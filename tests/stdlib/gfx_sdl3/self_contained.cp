/* Regression: including only stdlib/gfx_sdl3.hp must expose SDL3 and the C+
 * graphics facade.  The caller must not repeat #include <SDL3/SDL.h>. */
#include "stdlib/gfx_sdl3.hp"
#include <stdio.h>

int main(int argc, char **argv) {
    cplus_gfx_window g;
    const char *shot = argc > 1 ? argv[1] : "self_contained.bmp";
    int saved;

    g.window = (SDL_Window *)0;
    g.renderer = (SDL_Renderer *)0;
    if (!cplus_gfx_open(&g, "self-contained", 64, 48))
        return 2;
    cplus_gfx_clear(&g, 8, 16, 32);
    cplus_gfx_rect(&g, 2, 2, 16, 12, 200, 40, 40);
    cplus_gfx_line(&g, 0, 0, 63, 47, 10, 220, 10);
    cplus_gfx_circle(&g, 32, 24, 8, 30, 30, 220);
    cplus_gfx_color(&g, 255, 255, 255);
    cplus_gfx_text(&g, 4, 4, "self-contained");
    cplus_gfx_present(&g);
    saved = cplus_gfx_screenshot(&g, shot);
    cplus_gfx_close(&g);
    printf("GFX_SELF_CONTAINED saved=%d\n", saved);
    return saved ? 0 : 3;
}
