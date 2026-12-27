#include <pthread.h>

static int g;

static void *w(void *arg) {
    (void)arg;
    int *p = &g;
    {
        int local = 0;
        int *p = &local;
        *p = 1;
    }
    *p = 2;
    return 0;
}

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, w, 0);
    pthread_join(t, 0);
    return g;
}
