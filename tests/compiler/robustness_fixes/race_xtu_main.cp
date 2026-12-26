#include <pthread.h>
struct S { int value; };
static struct S obj;
static struct S *g = &obj;
extern void bump_xtu(void);
static void *w(void *p) { (void)p; bump_xtu(); return p; }
int main(void) { pthread_t a = 0, b = 0; pthread_create(&a, 0, w, 0); pthread_create(&b, 0, w, 0); pthread_join(a, 0); pthread_join(b, 0); return 0; }
