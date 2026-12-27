#include <stddef.h>
#include <cplus/cplus.h>
struct Node { int value; CPLUS_NULLABLE int *ptr; };
int main(void) { struct Node n = { 1, NULL }; return n.value; }
