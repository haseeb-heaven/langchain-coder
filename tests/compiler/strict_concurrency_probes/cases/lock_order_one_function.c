#include <pthread.h>

static pthread_mutex_t ma = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t mb = PTHREAD_MUTEX_INITIALIZER;
static int flag_a = 1;
static int flag_b = 0;

static void *worker(void *arg) {
    if (arg == (void *)&flag_a) {
        pthread_mutex_lock(&ma);
        pthread_mutex_lock(&mb);
        pthread_mutex_unlock(&mb);
        pthread_mutex_unlock(&ma);
    } else {
        pthread_mutex_lock(&mb);
        pthread_mutex_lock(&ma);
        pthread_mutex_unlock(&ma);
        pthread_mutex_unlock(&mb);
    }
    return 0;
}

int main(void) {
    pthread_t t1, t2;
    pthread_create(&t1, 0, worker, &flag_a);
    pthread_create(&t2, 0, worker, &flag_b);
    pthread_join(t1, 0);
    pthread_join(t2, 0);
    return 0;
}
