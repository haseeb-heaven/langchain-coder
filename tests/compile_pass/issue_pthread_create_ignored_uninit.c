#include <pthread.h>
static void *w(void *a){ (void)a; return 0; }
int main(void){
    pthread_t t;
    pthread_create(&t, 0, w, 0);
    pthread_join(t, 0);
    return 0;
}
