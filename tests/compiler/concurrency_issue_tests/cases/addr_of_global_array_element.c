#include <pthread.h>

static int ga[4];

static void *w(void *arg) {
    (void)arg;
    int *p = &ga[2];
    *p = 9;
    return 0;
}

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, w, 0);
    pthread_join(t, 0);
    return ga[2];
}
