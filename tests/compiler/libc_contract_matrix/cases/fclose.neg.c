#include <stdio.h>
int main(void){ FILE *f=fopen("/tmp/cplus_matrix.txt","w"); if(!f)return 1; fclose(f); fclose(f); return 0; }
