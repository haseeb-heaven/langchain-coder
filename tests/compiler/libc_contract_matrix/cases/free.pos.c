#include <stdio.h>
#include <stdlib.h>
int main(void){ int *p=malloc(16); if(p)free(p); return 0; }
