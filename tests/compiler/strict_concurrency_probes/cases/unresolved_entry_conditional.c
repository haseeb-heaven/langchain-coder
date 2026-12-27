#include <pthread.h>

static void *worker_a(void *arg) {
    (void)arg;
    return 0;
}

static void *worker_b(void *arg) {
    (void)arg;
    return 0;
}

static int pick;

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, pick ? worker_a : worker_b, 0);
    pthread_join(t, 0);
    return 0;
}
