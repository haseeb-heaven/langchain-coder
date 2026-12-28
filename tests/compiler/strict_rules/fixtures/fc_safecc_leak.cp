#include <cplus/cplus.h>
int f(int c) { int *p = cplus_alloc(sizeof(int)); if (c) return -1; cplus_release(p); return 0; }
int main(int argc, char **argv) { (void)argv; return f(argc > 1); }
