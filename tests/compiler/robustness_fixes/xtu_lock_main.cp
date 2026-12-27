#include <pthread.h>
void xtu_lock(pthread_mutex_t *m);
void xtu_unlock(pthread_mutex_t *m);
int g = 0;
pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static void *w(void *p) {
  (void)p;
  xtu_lock(&m);
  g = 1;
  xtu_unlock(&m);
  return p;
}
int main(void) {
  pthread_t t = 0;
  pthread_create(&t, 0, w, 0);
  pthread_join(t, 0);
  return 0;
}
