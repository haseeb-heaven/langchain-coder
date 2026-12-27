#include <pthread.h>

void *cross_tu_worker(void *arg);

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, cross_tu_worker, 0);
    pthread_join(t, 0);
    return 0;
}
