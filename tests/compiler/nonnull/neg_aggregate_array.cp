#include <stddef.h>
struct Node { int value; int *ptr; };
int main(void) { struct Node a[2] = { { 1, NULL }, { 2, 0 } }; return a[0].value; }
