#include <pthread.h>
extern void *(*entry_ptr)(void *);
static void spawn(void *(*fn)(void *)) {
    pthread_t t = 0;
    pthread_create(&t, 0, fn, 0);
    pthread_join(t, 0);
}
int main(void) { spawn(entry_ptr); return 0; }
