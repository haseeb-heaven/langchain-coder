#include <stdio.h>
#include <stdlib.h>
int main(void){ int *p=malloc(16); if(p){p[0]=1; free(p);} return 0; }
