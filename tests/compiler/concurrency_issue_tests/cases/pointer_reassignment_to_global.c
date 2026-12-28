#include <pthread.h>

static int g;

static void *w(void *arg) {
    (void)arg;
    int local = 0;
    int *p = &local;
    p = &g;
    *p = 11;
    (void)local;
    return 0;
}

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, w, 0);
    pthread_join(t, 0);
    return g;
}
