#include <pthread.h>

extern void external_step(void);
static int shared_counter;

static void *worker(void *arg) {
    (void)arg;
    external_step();
    shared_counter++;
    return 0;
}

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, worker, 0);
    pthread_join(t, 0);
    return shared_counter;
}
