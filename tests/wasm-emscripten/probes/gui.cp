/* gui.hp: Nuklear immediate-mode GUI rendered through SDL3. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/window.hp"
#include "stdlib/graphics.hp"
#include "stdlib/gui.hp"

int main(void) {
    error err = error();
    sdl core = sdl(SDL_INIT_VIDEO, &err);
    if (!core.valid()) {
        printf("gui sdl=0\n");
        return 0;
    }
    window win = window("C+ gui", 320, 200, 0, &err);
    renderer draw = renderer(win.native(), (const char *)0, &err);
    if (!win.valid() || !draw.valid()) {
        printf("gui valid=0\n");
        return 0;
    }
    gui ui = gui(win.native(), draw.native(), &err);
    if (!ui.valid()) {
        printf("gui valid=0\n");
        return 0;
    }
    int volume = 42;
    int clicks = 0;
    int frame;
    for (frame = 0; frame < 2; frame++) {
        ui.input_begin();
        ui.input_end();
        if (ui.window_begin("controls", 10.0f, 10.0f, 280.0f, 160.0f, 0)) {
            ui.layout_row_dynamic(24.0f, 1);
            ui.label("volume");
            ui.layout_row_dynamic(30.0f, 1);
            ui.slider(&volume, 0, 100);
            if (ui.button("increase"))
                clicks++;
        }
        ui.window_end();
        draw.set_color(24, 24, 24, 255, &err);
        draw.clear(&err);
        ui.render(1);
        draw.present(&err);
    }
    printf("gui valid=1 volume=%d clicks=%d\n", volume, clicks);
    ui.drop();
    draw.drop();
    win.drop();
    core.drop();
    return 0;
}
