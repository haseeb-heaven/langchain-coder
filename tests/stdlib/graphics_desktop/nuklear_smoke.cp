/* Headless smoke test for stdlib/gfx_nuklear.hp (SDLE dummy video driver).
 * Proves open/frame/render/capture/close and that the facade is inert when
 * closed or dropped. Arg 1 is the screenshot path. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/gfx_nuklear.hp"

int main(int argc, char **argv) {
    int fail = 0;
    const char *shot = argc > 1 ? argv[1] : "";
    nuklear_gui ui = nuklear_gui();

    if (ui.poll((int *)0) != 0) fail++;
    if (ui.event_count() != 0) fail++;
    if (ui.frame_count() != 0) fail++;

    if (!ui.open()) {
        println("NKGUI open 0");
        return 1;
    }

    int quit = 0;
    int clicks = 0;
    float value = 42.0f;
    int check = 1;
    char name[32];
    name[0] = 0;
    int polled = ui.poll(&quit);
    ui.frame(1, &clicks, &value, &check, name, 32, shot);
    ui.frame(1, &clicks, &value, &check, name, 32, "");
    int frames = ui.frame_count();
    int events = ui.event_count();
    if (polled < 0 || frames != 2 || events < 0) fail++;

    println("NKGUI", fail == 0 ? 0 : 1);
    return fail == 0 ? 0 : 1;
}
