#include <stdio.h>
#include <pthread.h>
#include <stdatomic.h>
struct S { atomic_int x; };
static struct S s;
static void *w(void *p){ (void)p; s.x++; return 0; }
static void *v(void *p){ (void)p; atomic_fetch_add(&s.x,1); return 0; }
int main(void){ pthread_t a,b; pthread_create(&a,0,w,0); pthread_create(&b,0,v,0); pthread_join(a,0); pthread_join(b,0); return atomic_load(&s.x); }
