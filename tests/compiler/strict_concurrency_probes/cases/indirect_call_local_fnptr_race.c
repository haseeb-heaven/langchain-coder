#include <pthread.h>

static int shared_counter;

static void bump(void) {
    shared_counter++;
}

static void *worker(void *arg) {
    (void)arg;
    void (*fn)(void) = bump;
    fn();
    return 0;
}

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, worker, 0);
    pthread_join(t, 0);
    return shared_counter;
}
