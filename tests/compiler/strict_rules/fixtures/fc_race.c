#include <pthread.h>
static int shared_counter = 0;
static void *worker(void *arg) { (void)arg; shared_counter++; return (void *)0; }
int main(void) { pthread_t a; pthread_create(&a, 0, worker, 0); pthread_join(a, 0); return 0; }
