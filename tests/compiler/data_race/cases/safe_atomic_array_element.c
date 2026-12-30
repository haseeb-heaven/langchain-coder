#include <stdio.h>
#include <pthread.h>
#include <stdatomic.h>
static atomic_int arr[2];
static void *w(void *p){ (void)p; arr[0]++; return 0; }
static void *v(void *p){ (void)p; atomic_fetch_add(&arr[0],1); return 0; }
int main(void){ pthread_t a,b; pthread_create(&a,0,w,0); pthread_create(&b,0,v,0); pthread_join(a,0); pthread_join(b,0); return arr[0]; }
