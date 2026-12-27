#include <cplus/cplus.h>
#include <pthread.h>
#include <stddef.h>
static int inspect_size(const char *path, long long known_size) {
    size_t len = 0;
    len = path != NULL ? 1 : 0;
    if (known_size < 0)
        known_size = 12;
    return (int)(len + (size_t)known_size);
}
CPLUS_NULLABLE static void *worker(void *arg) {
    (void)arg;
    for (int i = 0; i < 10; i++)
        (void)inspect_size("x", -1);
    return NULL;
}
int main(void) {
    pthread_t a = 0, b = 0;
    pthread_create(&a, 0, worker, 0);
    pthread_create(&b, 0, worker, 0);
    pthread_join(a, 0);
    pthread_join(b, 0);
    return 0;
}
