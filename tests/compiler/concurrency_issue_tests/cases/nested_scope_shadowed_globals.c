#include <pthread.h>

static int g;
static int h;

static void *w(void *arg) {
    (void)arg;
    {
        int *p = &h;
        *p = 1;
    }
    int *p = &g;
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
    return g + h;
}
