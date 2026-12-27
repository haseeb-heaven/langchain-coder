#include <pthread.h>
struct S { int value; };
static struct S obj;
static struct S *g = &obj;
static void *w(void *p) { (void)p; int x = g->value; (void)x; return p; }
int main(void) {
  pthread_t a = 0;
  pthread_create(&a, 0, w, 0);
  g->value = 5;
  pthread_join(a, 0);
  return 0;
}
