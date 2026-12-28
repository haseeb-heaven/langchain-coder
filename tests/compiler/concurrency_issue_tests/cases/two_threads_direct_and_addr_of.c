#include <pthread.h>

static int g;

static void *w1(void *arg) {
    (void)arg;
    g = 1;
    return 0;
}

static void *w2(void *arg) {
    (void)arg;
    int *p = &g;
    *p = 2;
    return 0;
}

int main(void) {
    pthread_t a;
    pthread_t b;
    pthread_create(&a, 0, w1, 0);
    pthread_create(&b, 0, w2, 0);
    pthread_join(a, 0);
    pthread_join(b, 0);
    return g;
}
