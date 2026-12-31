/* gameeng.hp: deterministic world logic, runs under node. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/gameeng.hp"

int main(void) {
    game_world w;
    int x = 0;
    int y = 0;
    int slot;
    game_world_init(&w);
    slot = game_add_entity(&w, 4, -2, 10);
    if (slot < 0)
        return 1;
    game_step(&w, 1.0f);
    if (game_entity_pos(&w, slot, &x, &y) != 0)
        return 2;
    printf("gameeng slot=%d x=%d y=%d\n", slot, x, y);
    game_kill(&w, slot);
    printf("gameeng alive_after_kill=%d\n",
           game_entity_pos(&w, slot, &x, &y) == 0);
    return 0;
}
