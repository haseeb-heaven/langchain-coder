#include <pthread.h>

struct S {
    pthread_mutex_t m;
};
static struct S s1 = {PTHREAD_MUTEX_INITIALIZER};
static struct S s2 = {PTHREAD_MUTEX_INITIALIZER};
static int g;

static void *wa(void *arg) {
    (void)arg;
    pthread_mutex_lock(&s1.m);
    g++;
    pthread_mutex_unlock(&s1.m);
    return 0;
}

static void *wb(void *arg) {
    (void)arg;
    pthread_mutex_lock(&s2.m);
    g++;
    pthread_mutex_unlock(&s2.m);
    return 0;
}

int main(void) {
    pthread_t a, b;
    pthread_create(&a, 0, wa, 0);
    pthread_create(&b, 0, wb, 0);
    pthread_join(a, 0);
    pthread_join(b, 0);
    return g;
}
