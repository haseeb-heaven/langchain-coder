/* spec: VIS-2: internal is callable inside the declaring directory. */
#include "vis_internal_same_dir_helper.hp"

int main(void) { return vis_same_dir(1) == 4 ? 0 : 1; }
