#include <pthread.h>

struct Pair { int first; int second; };
static struct Pair gp;

static void *w(void *arg) {
    (void)arg;
    int *p = &gp.first;
    *p = 5;
    return 0;
}

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, w, 0);
    pthread_join(t, 0);
    return gp.first;
}
