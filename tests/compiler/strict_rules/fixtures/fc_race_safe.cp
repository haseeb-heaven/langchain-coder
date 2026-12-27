#include "cplus/cplus.h"
#include <pthread.h>
static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static int g;
CPLUS_NULLABLE static void *worker(void *arg) { (void)arg; pthread_mutex_lock(&m); g++; pthread_mutex_unlock(&m); return NULL; }
int main(void) { pthread_t t = 0; pthread_create(&t, 0, worker, 0); pthread_join(t, 0); return 0; }
