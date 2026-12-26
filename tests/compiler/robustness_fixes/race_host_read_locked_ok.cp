#include <pthread.h>
int g = 0;
pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static void *w(void *p) {
  (void)p;
  pthread_mutex_lock(&m);
  g = 1;
  pthread_mutex_unlock(&m);
  return p;
}
int main(void) {
  pthread_t t = 0;
  pthread_create(&t, 0, w, 0);
  pthread_mutex_lock(&m);
  int x = g;
  (void)x;
  pthread_mutex_unlock(&m);
  pthread_join(t, 0);
  return 0;
}
