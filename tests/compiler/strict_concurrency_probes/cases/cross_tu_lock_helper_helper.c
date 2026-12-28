#include <pthread.h>

static int shared_counter;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

void cross_tu_locked_inc(void) {
    pthread_mutex_lock(&lock);
    shared_counter++;
    pthread_mutex_unlock(&lock);
}
