#include <pthread.h>

void cross_tu_locked_inc(void);

static void *worker(void *arg) {
    (void)arg;
    cross_tu_locked_inc();
    return 0;
}

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, worker, 0);
    pthread_join(t, 0);
    return 0;
}
