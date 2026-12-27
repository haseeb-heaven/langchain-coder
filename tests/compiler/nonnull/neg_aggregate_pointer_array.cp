#include <stddef.h>
struct Holder { int *ptrs[2]; };
int main(void) { struct Holder h = { { NULL, NULL } }; return 0; }
