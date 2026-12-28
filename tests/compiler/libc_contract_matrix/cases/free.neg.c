#include <stdio.h>
#include <stdlib.h>
int main(void){ int *p=malloc(16); if(!p)return 1; free(p+1); return 0; }
