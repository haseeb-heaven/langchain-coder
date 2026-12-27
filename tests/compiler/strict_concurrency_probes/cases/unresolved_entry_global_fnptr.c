#include <pthread.h>

static void *(*entry_slot)(void *);

static void *worker(void *arg) {
    (void)arg;
    return 0;
}

int main(void) {
    entry_slot = worker;
    pthread_t t;
    pthread_create(&t, 0, entry_slot, 0);
    pthread_join(t, 0);
    return 0;
}
