#include <pthread.h>
struct S { int value; };
static struct S obj;
static struct S *g = &obj;
static void *w(void *p) { (void)p; g->value++; return p; }
static void spawn(void *(*fn)(void *)) { pthread_t t = 0; pthread_create(&t, 0, fn, 0); pthread_join(t, 0); }
int main(void) { spawn(w); return 0; }
