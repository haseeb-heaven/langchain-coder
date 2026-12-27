#include <pthread.h>

struct Pair { int first; int second; };

static void *w(void *arg) {
    (void)arg;
    int local = 0;
    int *p = &local;
    *p = 5;
    struct Pair sp = {0, 0};
    struct Pair *q = &sp;
    q->first = 2;
    int buf[4] = {0, 0, 0, 0};
    int *bp = &buf[1];
    *bp = 3;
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
