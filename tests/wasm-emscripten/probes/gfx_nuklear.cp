/* gfx_nuklear.hp: plain-C Nuklear backend bound by the C+ facade. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "cplus/gfx_nuklear.hp"

int main(void) {
    nuklear_gui g = nuklear_gui();
    if (!g.open()) {
        printf("gfx_nuklear open=0\n");
        return 0;
    }
    int quit = 0;
    int clicks = 0;
    float value = 0.5f;
    int check = 1;
    char name[32] = "cplus";
    g.poll(&quit);
    g.frame(1, &clicks, &value, &check, name, (int)sizeof(name), (const char *)0);
    printf("gfx_nuklear open=1 frames=%d events=%d\n", g.frame_count(),
           g.event_count());
    g.drop();
    return 0;
}
