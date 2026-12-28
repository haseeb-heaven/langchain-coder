#include "fc_visibility_module.hp"

int main(void) { return fc_public_wrapper(2) == 6 ? 0 : 1; }
