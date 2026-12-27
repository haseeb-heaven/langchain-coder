#include <pthread.h>

static void *w(void *arg) {
    (void)arg;
    int local = 0;
    int *p = &local;
    {
        int other = 0;
        int *p = &other;
        *p = 1;
    }
    *p = 2;
    return 0;
}

int main(void) {
    pthread_t a;
    pthread_t b;
    pthread_create(&a, 0, w, 0);
    pthread_create(&b, 0, w, 0);
    pthread_join(a, 0);
    pthread_join(b, 0);
    return 0;
}
