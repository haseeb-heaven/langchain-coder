#include <pthread.h>

static int shared_counter;
static void (*hook)(void);

static void bump(void) {
    shared_counter++;
}

static void *worker(void *arg) {
    (void)arg;
    hook();
    return 0;
}

int main(void) {
    hook = bump;
    pthread_t t;
    pthread_create(&t, 0, worker, 0);
    pthread_join(t, 0);
    return shared_counter;
}
