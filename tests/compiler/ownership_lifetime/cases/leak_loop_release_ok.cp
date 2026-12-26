#include <cplus/cplus.h>
int f(int n) { int acc = 0; for (int i = 0; i < n; i++) { int *p = cplus_alloc(sizeof(int)); if (!p) return 1; *p = i; if (i == 1) { cplus_release(p); break; } acc += *p; cplus_release(p); } return acc; }
int main(int argc, char **argv) { (void)argv; return f(argc > 1 ? 3 : 0); }
