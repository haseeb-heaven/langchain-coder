#include <stdio.h>
#include <stdlib.h>
int main(void){ int *p=calloc(1,4); p[9]=1; free(p); return 0; }
