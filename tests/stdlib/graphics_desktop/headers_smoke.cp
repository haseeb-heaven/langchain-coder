/* Desktop correctness smoke: the pure (non-SDL) C+ graphics headers.
 * Covers gameeng.hp, scene3d.hp and advanced_color.hp without a window. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/gameeng.hp"
#include "stdlib/scene3d.hp"
#include "stdlib/advanced_color.hp"

int main(void) {
    int fail = 0;

    game_world world;
    game_world_init(&world);
    int slot = game_add_entity(&world, 4, -2, 10);
    game_step(&world, 0.5f);
    int x = 0;
    int y = 0;
    int found = game_entity_pos(&world, slot, &x, &y);
    int killed = game_kill(&world, slot);
    if (slot != 0 || found != 0 || x != 3 || y != -1 || killed != 0)
        fail++;
    println("GAMEENG", fail == 0 ? 1 : 0);

    error err = error();
    scene3d_scene scene;
    int inited = scene3d_init(&scene, (const stdlib_allocator *)0, &err);
    if (inited != STDLIB_OK)
        return 1;
    size_t child = scene3d_node_add(&scene, SCENE3D_ROOT_INDEX, "child", &err);
    size_t order[4];
    size_t count = 0;
    int walked = scene3d_traverse(&scene, SCENE3D_ROOT_INDEX, order, 4, &count,
                                  &err);
    int depth_ok = child != SCENE3D_NO_INDEX &&
                   scene3d_node_depth(&scene, child) == 1;
    int order_ok = walked == STDLIB_OK && count == 2 && order[0] == 0 &&
                   order[1] == child;
    if (!depth_ok || !order_ok)
        fail++;
    scene3d_drop(&scene);
    println("SCENE3D", fail == 0 ? 1 : 0);

    ColorRGB red = ColorRGB(1.0, 0.0, 0.0);
    ColorRGB swapped = red.bgr();
    HsvColor hsv = HsvColor(120.0, 1.0, 1.0);
    int color_ok = color_channel_percent(red.red()) == 100 &&
                   color_channel_percent(swapped.blue()) == 100 &&
                   color_round_degrees(hsv.hue()) == 120;
    if (!color_ok)
        fail++;
    println("COLOR", fail == 0 ? 1 : 0);

    println("GRAPHICS_PURE", fail == 0 ? 0 : 1);
    return fail == 0 ? 0 : 1;
}
