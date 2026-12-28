#include <cplus/cplus.h>
int f(int c) { int *p = cplus_alloc(sizeof(int)); if (!p) return 1; if (c) cplus_release(p); return 0; }
int main(int argc, char **argv) { (void)argv; return f(argc > 1); }
