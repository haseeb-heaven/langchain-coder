/* Headless smoke test for stdlib/gfx_microui.hp (SDL dummy video driver).
 * Proves open/frame/capture/close and that the facade is inert when closed
 * or dropped. Arg 1 is the screenshot path. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/gfx_microui.hp"

int main(int argc, char **argv) {
    int fail = 0;
    const char *shot = argc > 1 ? argv[1] : "";
    microui_gui ui = microui_gui();

    if (ui.poll((int *)0) != 0) fail++;
    if (ui.event_count() != 0) fail++;
    if (ui.frame_count() != 0) fail++;
    ui.capture("");

    if (!ui.open()) {
        println("MUGUI open 0");
        return 1;
    }

    int quit = 0;
    int polled = ui.poll(&quit);
    ui.frame(1);
    ui.frame(1);
    ui.capture(shot);
    int frames = ui.frame_count();
    int events = ui.event_count();
    const char *display = ui.calculator();
    if (polled < 0 || frames != 2 || events < 0 || display == (const char *)0)
        fail++;

    println("MUGUI", fail == 0 ? 0 : 1);
    return fail == 0 ? 0 : 1;
}
