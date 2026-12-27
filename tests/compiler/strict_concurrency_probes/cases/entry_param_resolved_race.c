#include <pthread.h>

static int shared_counter;

static void *worker(void *arg) {
    (void)arg;
    shared_counter++;
    return 0;
}

static void spawn_with(pthread_t *t, void *(*entry)(void *)) {
    pthread_create(t, 0, entry, 0);
}

int main(void) {
    pthread_t t;
    spawn_with(&t, worker);
    pthread_join(t, 0);
    return shared_counter;
}
