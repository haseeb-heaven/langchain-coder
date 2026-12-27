#include <pthread.h>

static int shared_counter;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static void bump_locked(void) {
    pthread_mutex_lock(&lock);
    shared_counter++;
    pthread_mutex_unlock(&lock);
}

static void *worker(void *arg) {
    (void)arg;
    bump_locked();
    return 0;
}

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, worker, 0);
    pthread_join(t, 0);
    return shared_counter;
}
