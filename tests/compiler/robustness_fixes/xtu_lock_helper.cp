#include <pthread.h>
void xtu_lock(pthread_mutex_t *m) { pthread_mutex_lock(m); }
void xtu_unlock(pthread_mutex_t *m) { pthread_mutex_unlock(m); }
