/* input.hp: SDL3 event polling and device state (browser canvas input). */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/input.hp"

int main(void) {
    SDL_Event event;
    const bool *keys;
    float mouse_x = 0;
    float mouse_y = 0;
    unsigned buttons;
    int pumped = poll_event(&event);
    keys = keyboard_state();
    buttons = mouse_state(&mouse_x, &mouse_y);
    printf("input pumped=%d keys=%d buttons=%d left=%d\n", pumped,
           keys != (const bool *)0, buttons, mouse_button_left(buttons));
    return 0;
}
