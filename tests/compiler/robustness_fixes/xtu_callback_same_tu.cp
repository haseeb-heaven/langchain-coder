#include <stdlib.h>
#include <stdio.h>
typedef void (*release_cb)(void *);
static void run_callback(void *p, release_cb cb) { cb(p); }
static void my_free(void *p) { free(p); }
int main(void) {
    int *q = malloc(sizeof(int));
    *q = 7;
    run_callback(q, my_free);
    printf("%d\n", *q);
    return 0;
}
