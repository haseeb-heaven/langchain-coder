#include <pthread.h>

extern void external_step(void);

static void helper(void) {
    external_step();
}

static void *worker(void *arg) {
    (void)arg;
    helper();
    return 0;
}

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, worker, 0);
    pthread_join(t, 0);
    return 0;
}
