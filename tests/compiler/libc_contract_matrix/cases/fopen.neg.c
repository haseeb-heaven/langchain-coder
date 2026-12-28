#include <stdio.h>
int main(void){ FILE *f=fopen("/tmp/cplus_matrix.txt","w"); if(!f)return 1; fclose(f); fputc('x',f); return 0; }
