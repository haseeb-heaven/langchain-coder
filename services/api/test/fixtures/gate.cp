#include <stdio.h>

#ifndef ENABLE_GREETING
#Error "ENABLE_GREETING is not defined"
#endif

int main(void) {
    printf("greeting\n");
    return 0;
}
