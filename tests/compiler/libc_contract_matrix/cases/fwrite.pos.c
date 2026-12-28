#include <stdio.h>
int main(void){ char b[4]={0}; FILE *f=fopen("/tmp/cplus_matrix.txt","wb"); if(!f)return 1; size_t n=fwrite(b,1,4,f); fclose(f); return n==4?0:1; }
