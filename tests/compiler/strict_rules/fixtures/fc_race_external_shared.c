#include <pthread.h>
#include <time.h>

static time_t now = 1700000000;

static void *worker_one(void *arg) {
  (void)arg;
  struct tm *t = localtime(&now);
  int y = t->tm_year;
  (void)y;
  return 0;
}

static void *worker_two(void *arg) {
  (void)arg;
  struct tm *t = localtime(&now);
  int y = t->tm_mon;
  (void)y;
  return 0;
}

int main(void) {
  pthread_t a = 0, b = 0;
  pthread_create(&a, 0, worker_one, 0);
  pthread_create(&b, 0, worker_two, 0);
  pthread_join(a, 0);
  pthread_join(b, 0);
  return 0;
}
