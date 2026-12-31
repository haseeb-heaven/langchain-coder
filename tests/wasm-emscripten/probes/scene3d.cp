/* scene3d.hp: scene graph + transform math, runs under node. */
#include <stdio.h>
#include "cplus/cplus.h"
#include "stdlib/error.hp"
#include "stdlib/alloc_iface.hp"
#include "stdlib/scene3d.hp"

int main(void) {
    error err = error();
    stdlib_allocator heap = stdlib_heap_allocator();
    scene3d_scene sc;
    scene3d_transform t;
    size_t child;
    if (scene3d_init(&sc, &heap, &err) != STDLIB_OK)
        return 1;
    child = scene3d_node_add(&sc, SCENE3D_ROOT_INDEX, "mesh", &err);
    if (child == SCENE3D_NO_INDEX)
        return 2;
    t = scene3d_transform_identity();
    if (scene3d_node_transform_set(&sc, child, &t, &err) != STDLIB_OK)
        return 3;
    printf("scene3d count=%zu child=%zu depth=%zu scale=%.1f\n",
           scene3d_count(&sc), child, scene3d_node_depth(&sc, child),
           (double)t.scale.x);
    printf("scene3d root=%d scale_y=%.1f\n",
           scene3d_root(&sc) == SCENE3D_ROOT_INDEX, (double)t.scale.y);
    scene3d_drop(&sc);
    return 0;
}
