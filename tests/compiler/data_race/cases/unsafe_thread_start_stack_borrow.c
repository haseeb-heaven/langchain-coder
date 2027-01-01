#include "cplus/cplus.h"
#include "stdlib/thread.hp"
static void *w(void *p){ int *v = (int *)p; *v = 1; return 0; }
int main(void){ Error e = Error(); int local = 0; thread t = thread(); t.start(w, &local, &e); t.join(0, &e); return local; }
