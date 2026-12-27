#include <pthread.h>
#include <stdlib.h>
#include <time.h>
static void *w(void *p) {
  (void)p;
  time_t t = time((time_t *)0);
  int r = rand();
  (void)t;
  (void)r;
  return p;
}
int main(void) {
  pthread_t t = 0;
  pthread_create(&t, 0, w, 0);
  pthread_join(t, 0);
  return 0;
}
