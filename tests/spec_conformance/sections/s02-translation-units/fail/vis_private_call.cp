/* spec: VIS-1: private is rejected from another file. */
#include "vis_private_helper.hp"

int main(void) { return vis_private_helper(1); }
