#include <stdio.h>
#include <stdlib.h>
int main(void){ int *p=calloc(4,4); if(p){p[0]=1; free(p);} return 0; }
