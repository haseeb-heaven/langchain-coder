#include <pthread.h>

static int g;
static pthread_mutex_t m1 = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t m2 = PTHREAD_MUTEX_INITIALIZER;

static void f(void) {
    pthread_mutex_lock(&m1);
    g++;
    pthread_mutex_unlock(&m1);
}

static void h(void) {
    pthread_mutex_lock(&m2);
    g++;
    pthread_mutex_unlock(&m2);
}

static void *worker(void *arg) {
    (void)arg;
    f();
    h();
    return 0;
}

int main(void) {
    pthread_t a, b;
    pthread_create(&a, 0, worker, 0);
    pthread_create(&b, 0, worker, 0);
    pthread_join(a, 0);
    pthread_join(b, 0);
    return g;
}
