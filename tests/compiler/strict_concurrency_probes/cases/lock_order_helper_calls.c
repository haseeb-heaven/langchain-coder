#include <pthread.h>

static pthread_mutex_t ma = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t mb = PTHREAD_MUTEX_INITIALIZER;

static void second_a(void) {
    pthread_mutex_lock(&ma);
    pthread_mutex_unlock(&ma);
}
static void second_b(void) {
    pthread_mutex_lock(&mb);
    pthread_mutex_unlock(&mb);
}
static void first(void) {
    pthread_mutex_lock(&ma);
    second_b(); /* acquires mb while holding ma (#1101) */
    pthread_mutex_unlock(&ma);
}
static void other(void) {
    pthread_mutex_lock(&mb);
    second_a(); /* acquires ma while holding mb (#1101) */
    pthread_mutex_unlock(&mb);
}

static void *w1(void *arg) {
    (void)arg;
    first();
    return 0;
}
static void *w2(void *arg) {
    (void)arg;
    other();
    return 0;
}

int main(void) {
    pthread_t a, b;
    pthread_create(&a, 0, w1, 0);
    pthread_create(&b, 0, w2, 0);
    pthread_join(a, 0);
    pthread_join(b, 0);
    return 0;
}
