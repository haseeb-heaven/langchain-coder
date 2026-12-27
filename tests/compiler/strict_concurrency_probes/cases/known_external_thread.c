#include <pthread.h>
#include <stdio.h>

static void *worker(void *arg) {
    (void)arg;
    printf("worker\n");
    return 0;
}

int main(void) {
    pthread_t t;
    pthread_create(&t, 0, worker, 0);
    pthread_join(t, 0);
    return 0;
}
