#include <stdio.h>
#include <stdlib.h>
int main(void){ int *p=malloc(4); if(!p)return 1; int *q=realloc(p,64); if(!q)return 1; q[9]=1; free(q); return 0; }
