/* graphics.hp: SDL3 renderer + surface readback (browser canvas). */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/window.hp"
#include "stdlib/graphics.hp"

int main(void) {
    error err = error();
    sdl core = sdl(SDL_INIT_VIDEO, &err);
    if (!core.valid()) {
        printf("graphics sdl=0\n");
        return 0;
    }
    window win = window("C+ graphics", 160, 120, 0, &err);
    renderer draw = renderer(win.native(), (const char *)0, &err);
    if (!win.valid() || !draw.valid()) {
        printf("graphics valid=0\n");
        return 0;
    }
    draw.set_color(20, 20, 40, 255, &err);
    draw.clear(&err);
    draw.set_color(0, 200, 0, 255, &err);
    draw.fill_rect(16.0f, 16.0f, 64.0f, 48.0f, &err);
    draw.present(&err);
    surface shot = draw.read(&err);
    printf("graphics valid=1 shot=%d %dx%d\n", shot.valid(), shot.width(),
           shot.height());
    shot.drop();
    draw.drop();
    win.drop();
    core.drop();
    return 0;
}
