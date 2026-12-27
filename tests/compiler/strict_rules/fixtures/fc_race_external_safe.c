#include <pthread.h>
#include <time.h>

static void *worker(void *arg) {
  (void)arg;
  time_t t = time((time_t *)0);
  (void)t;
  return 0;
}

int main(void) {
  pthread_t a = 0, b = 0;
  pthread_create(&a, 0, worker, 0);
  pthread_create(&b, 0, worker, 0);
  pthread_join(a, 0);
  pthread_join(b, 0);
  return 0;
}
