#include <stddef.h>
struct Node { int value; int *ptr; };
int main(void) { struct Node n = { 1, NULL }; return n.value; }
