#include <pthread.h>
int g = 0;
static void *w(void *p) { (void)p; g = 1; return p; }
static void start(void *(*fn)(void *), void *arg) {
  pthread_t t = 0;
  pthread_create(&t, 0, fn, arg);
  pthread_join(t, 0);
}
static void dispatch(void *(*cb)(void *), void *arg) { start(cb, arg); }
int main(void) { dispatch(w, 0); return 0; }
