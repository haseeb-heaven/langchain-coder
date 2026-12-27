/* spec: VIS-1: a private function is rejected outside its declaring file. */
#include "../include/module.hp"

int main(void) { return mod_private(2); }
