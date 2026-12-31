/* window.hp: SDL3 window lifetime (browser canvas). */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/window.hp"

int main(void) {
    error err = error();
    sdl core = sdl(SDL_INIT_VIDEO, &err);
    if (!core.valid()) {
        printf("window sdl=0\n");
        return 0;
    }
    window win = window("C+ window", 320, 200, 0, &err);
    int width = 0;
    int height = 0;
    win.size(&width, &height, &err);
    printf("window sdl=1 valid=%d width=%d height=%d\n", win.valid(), width,
           height);
    win.drop();
    core.drop();
    return 0;
}
