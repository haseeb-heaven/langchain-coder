/* Regression test for #1098: input fed to the Nuklear backend in ng_poll()
 * must survive to the widgets that ng_ui() reads in the same frame.
 * A synthetic SDL mouse motion + press over the demo's "Click me" button must
 * increment the click counter (observed as clicks 0 -> 1), and the frame
 * after it, which carries no new input, must not re-report the same click. */
#include <stdio.h>
#include <string.h>
#include <SDL3/SDL.h>
#include "cplus/cplus.h"
#include "stdlib/nuklear/nuklear_gui_api.h"

int main(void) {
    int quit = 0;
    int clicks = 0;
    int check = 1;
    float value = 42.0f;
    char name[32];
    int count = 0;
    void *g;
    void *ws;
    SDL_Window *win;
    SDL_Event ev;

    name[0] = 0;
    g = ng_init();
    if (g == (void *)0)
        return 2;
    ws = (void *)SDL_GetWindows(&count);
    if (count <= 0 || ws == (void *)0)
        return 3;
    win = ((SDL_Window **)ws)[0];

    /* Lay the demo out once so the button is live. */
    ng_poll(g, &quit);
    ng_ui(g, 0, &clicks, &value, &check, name, 32);
    ng_render(g, (const char *)0);

    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_EVENT_MOUSE_MOTION;
    ev.motion.windowID = SDL_GetWindowID(win);
    ev.motion.x = 120.0f;
    ev.motion.y = 100.0f;
    if (!SDL_PushEvent(&ev))
        return 4;

    memset(&ev, 0, sizeof(ev));
    ev.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    ev.button.windowID = SDL_GetWindowID(win);
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.down = 1;
    ev.button.x = 120.0f;
    ev.button.y = 100.0f;
    if (!SDL_PushEvent(&ev))
        return 5;

    int before = clicks;
    ng_poll(g, &quit);
    ng_ui(g, 0, &clicks, &value, &check, name, 32);
    ng_render(g, (const char *)0);
    int after = clicks;

    ng_poll(g, &quit);
    ng_ui(g, 0, &clicks, &value, &check, name, 32);
    int later = clicks;

    printf("nuklear_input clicks %d -> %d (next %d, events %d)\n",
           before, after, later, ng_events_seen(g));
    ng_drop(g);
    return (after == before + 1 && later == after) ? 0 : 1;
}
