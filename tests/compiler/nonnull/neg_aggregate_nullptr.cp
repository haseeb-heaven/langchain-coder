#include <cplus/cplus.h>
struct Node { int value; cplus_nonnull int *ptr; };
int main(void) { struct Node n = { 1, nullptr }; return n.value; }
