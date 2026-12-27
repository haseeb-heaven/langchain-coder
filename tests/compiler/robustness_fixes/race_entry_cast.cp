#include <pthread.h>
struct S { int value; };
static struct S obj;
static struct S *g = &obj;
static void *w(void *p) { (void)p; g->value++; return p; }
int main(void) { pthread_t a = 0, b = 0; pthread_create(&a, 0, (void *(*)(void *))w, 0); pthread_create(&b, 0, (void *(*)(void *))w, 0); pthread_join(a, 0); pthread_join(b, 0); return 0; }
