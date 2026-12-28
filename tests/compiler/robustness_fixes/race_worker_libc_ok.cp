#include <pthread.h>
#include <stdlib.h>
#include <time.h>
#include <math.h>
static void *w(void *p) {
  (void)p;
  time_t t = time((time_t *)0);
  double d = sqrt((double)t);
  (void)t;
  (void)d;
  return p;
}
int main(void) {
  pthread_t t = 0;
  pthread_create(&t, 0, w, 0);
  pthread_join(t, 0);
  return 0;
}
