#include <pthread.h>

typedef void *(*thread_fn)(void *);

static void *worker(void *arg) {
    (void)arg;
    return 0;
}

static thread_fn choose_entry(void) {
    return worker;
}

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, choose_entry(), 0);
    pthread_join(t, 0);
    return 0;
}
