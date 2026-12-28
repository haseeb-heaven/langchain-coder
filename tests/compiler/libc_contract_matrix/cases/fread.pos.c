#include <stdio.h>
int main(void){ char b[4]; FILE *f=fopen("/tmp/cplus_matrix.txt","rb"); if(!f)return 1; size_t n=fread(b,1,4,f); fclose(f); return n==4?0:1; }
