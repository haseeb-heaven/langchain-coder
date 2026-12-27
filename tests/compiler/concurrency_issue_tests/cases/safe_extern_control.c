#include <string.h>
#include <pthread.h>

static void *w(void *arg) {
    (void)arg;
    size_t n = strlen("thread-safe external");
    (void)n;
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
