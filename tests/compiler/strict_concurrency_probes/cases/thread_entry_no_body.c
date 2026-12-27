#include <pthread.h>

void *external_worker(void *arg);

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, external_worker, 0);
    pthread_join(t, 0);
    return 0;
}
