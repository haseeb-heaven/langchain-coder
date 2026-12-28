#include <pthread.h>
#include <stdatomic.h>
static atomic_int a;
static void *worker(void *arg) { (void)arg; atomic_store_explicit(&a, 1, memory_order_acquire); return (void *)0; }
int main(void) { pthread_t t; pthread_create(&t, 0, worker, 0); pthread_join(t, 0); return 0; }
